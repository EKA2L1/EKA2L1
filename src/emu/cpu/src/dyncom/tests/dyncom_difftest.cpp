/*
 * Copyright (c) 2026 EKA2L1 Team.
 *
 * Differential test harness for the dyncom interpreter.
 *
 * Standalone host tool (no Catch2 dependency) that runs randomized ARM
 * instruction cases through the dyncom interpreter and checks the guest-visible
 * result against:
 *   (a) an independent golden ALU model (data-processing semantics + the ARM
 *       barrel-shifter carry-out rules) -- the fixed reference that the
 *       semantic optimizations (shifter specialization, lazy flags, inline
 *       AddWithCarry) must keep matching, and
 *   (b) a second dyncom instance (self-A/B) -- so a dispatch-shape optimization
 *       gated behind a flag can be proven behaviour-preserving by toggling it
 *       on one side.
 *
 * A negative-control case deliberately perturbs the result to prove the
 * comparator actually detects a divergence (a harness that can never fail is
 * useless).
 *
 * Build:  cmake -DEKA2L1_BUILD_DYNCOM_DIFFTEST=ON ...   (needs dynarmic)
 * Run:    scripts/cpu_difftest.sh   (exits non-zero on the first divergence)
 */

#include <cpu/arm_dynarmic.h>
#include <cpu/ekalynx.h>
#include <cpu/dyncom/arm_dyncom.h>
#include <cpu/dyncom/arm_dyncom_thumb.h>
#include <cpu/dyncom/vfp/asm_vfp.h>
#include <cpu/dyncom/vfp/vfp.h>
#include <cpu/12l1r/exclusive_monitor.h>

#include <common/log.h>
#include <common/types.h>

#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string_view>
#include <vector>

using namespace eka2l1;
using namespace eka2l1::arm;

namespace {

constexpr std::uint32_t MEM_SIZE = 0x10000; // 64 KB flat memory
constexpr std::size_t PAGE_BITS = 12;
constexpr std::uint32_t PAGE_MASK = (1u << PAGE_BITS) - 1;

// ---------------------------------------------------------------------------
// dyncom core over a flat memory buffer
// ---------------------------------------------------------------------------
struct diff_env {
    std::vector<std::uint8_t> mem;
    r12l1::exclusive_monitor monitor;
    diff_env()
        : mem(MEM_SIZE, 0)
        , monitor(1) {
    }
};

template <typename Core>
std::unique_ptr<Core> wire_core(diff_env &env, std::unique_ptr<Core> core) {
    std::uint8_t *base = env.mem.data();
    Core *cp = core.get();

    auto seed_tlb = [cp, base](std::uint32_t addr) {
        const std::uint32_t page = addr & ~PAGE_MASK;
        cp->set_tlb_page(page, base + page, prot_read_write);
    };

    core->read_code = [base](const address a, std::uint32_t *r) -> bool {
        if (a + 4 > MEM_SIZE)
            return false;
        std::memcpy(r, base + a, 4);
        return true;
    };
    core->read_8bit = [base, seed_tlb](const address a, std::uint8_t *r) -> bool {
        if (a >= MEM_SIZE)
            return false;
        *r = base[a];
        seed_tlb(a);
        return true;
    };
    core->read_16bit = [base, seed_tlb](const address a, std::uint16_t *r) -> bool {
        if (a + 2 > MEM_SIZE)
            return false;
        std::memcpy(r, base + a, 2);
        seed_tlb(a);
        return true;
    };
    core->read_32bit = [base, seed_tlb](const address a, std::uint32_t *r) -> bool {
        if (a + 4 > MEM_SIZE)
            return false;
        std::memcpy(r, base + a, 4);
        seed_tlb(a);
        return true;
    };
    core->read_64bit = [base, seed_tlb](const address a, std::uint64_t *r) -> bool {
        if (a + 8 > MEM_SIZE)
            return false;
        std::memcpy(r, base + a, 8);
        seed_tlb(a);
        return true;
    };
    core->write_8bit = [base, seed_tlb](const address a, std::uint8_t *v) -> bool {
        if (a >= MEM_SIZE)
            return false;
        base[a] = *v;
        seed_tlb(a);
        return true;
    };
    core->write_16bit = [base, seed_tlb](const address a, std::uint16_t *v) -> bool {
        if (a + 2 > MEM_SIZE)
            return false;
        std::memcpy(base + a, v, 2);
        seed_tlb(a);
        return true;
    };
    core->write_32bit = [base, seed_tlb](const address a, std::uint32_t *v) -> bool {
        if (a + 4 > MEM_SIZE)
            return false;
        std::memcpy(base + a, v, 4);
        seed_tlb(a);
        return true;
    };
    core->write_64bit = [base, seed_tlb](const address a, std::uint64_t *v) -> bool {
        if (a + 8 > MEM_SIZE)
            return false;
        std::memcpy(base + a, v, 8);
        seed_tlb(a);
        return true;
    };

    core->exception_handler = [](exception_type, const std::uint32_t) -> bool { return false; };
    core->system_call_handler = [](const std::uint32_t) {};

    return core;
}

// ---------------------------------------------------------------------------
// Guest-visible state snapshot
// ---------------------------------------------------------------------------
struct cpu_state {
    std::uint32_t reg[16];
    std::uint32_t cpsr;

    bool operator==(const cpu_state &o) const {
        return std::memcmp(this, &o, sizeof(cpu_state)) == 0;
    }
};

cpu_state read_state(core &c) {
    cpu_state s{};
    for (std::size_t i = 0; i < 16; i++) {
        s.reg[i] = c.get_reg(i);
    }
    s.cpsr = c.get_cpsr();
    return s;
}

void write_state(core &c, const cpu_state &s) {
    for (std::size_t i = 0; i < 16; i++) {
        c.set_reg(i, s.reg[i]);
    }
    c.set_cpsr(s.cpsr);
}

// ---------------------------------------------------------------------------
// Golden ALU model (independent reference) -- ARM data-processing
// ---------------------------------------------------------------------------
constexpr std::uint32_t N_BIT = 1u << 31;
constexpr std::uint32_t Z_BIT = 1u << 30;
constexpr std::uint32_t C_BIT = 1u << 29;
constexpr std::uint32_t V_BIT = 1u << 28;

bool cond_passed(std::uint32_t cond, std::uint32_t cpsr) {
    const bool n = cpsr & N_BIT, z = cpsr & Z_BIT, c = cpsr & C_BIT, v = cpsr & V_BIT;
    switch (cond) {
    case 0x0: return z;                       // EQ
    case 0x1: return !z;                      // NE
    case 0x2: return c;                       // CS
    case 0x3: return !c;                      // CC
    case 0x4: return n;                       // MI
    case 0x5: return !n;                      // PL
    case 0x6: return v;                       // VS
    case 0x7: return !v;                      // VC
    case 0x8: return c && !z;                 // HI
    case 0x9: return !c || z;                 // LS
    case 0xA: return n == v;                  // GE
    case 0xB: return n != v;                  // LT
    case 0xC: return !z && (n == v);          // GT
    case 0xD: return z || (n != v);           // LE
    case 0xE: return true;                    // AL
    default: return true;
    }
}

// Independent add-with-carry (64-bit; deliberately NOT the interpreter's
// __builtin version, so it cross-checks rather than mirrors a bug).
std::uint32_t golden_addc(std::uint32_t a, std::uint32_t b, std::uint32_t cin, bool *carry, bool *overflow) {
    const std::uint64_t usum = (std::uint64_t)a + (std::uint64_t)b + (std::uint64_t)cin;
    const std::int64_t ssum = (std::int64_t)(std::int32_t)a + (std::int64_t)(std::int32_t)b + (std::int64_t)cin;
    const std::uint32_t r = (std::uint32_t)usum;
    *carry = (usum >> 32) != 0;
    *overflow = ((std::int64_t)(std::int32_t)r != ssum);
    return r;
}

// Barrel shifter (immediate-specified shifts + the immediate-operand rotate).
// Returns the operand value and the shifter carry-out.
std::uint32_t golden_shifter(std::uint32_t op2_field, bool is_immediate, const std::uint32_t *regs,
    bool carry_in, bool *carry_out) {
    if (is_immediate) {
        const std::uint32_t imm8 = op2_field & 0xFF;
        const std::uint32_t rot = ((op2_field >> 8) & 0xF) * 2;
        const std::uint32_t val = (rot == 0) ? imm8 : ((imm8 >> rot) | (imm8 << (32 - rot)));
        *carry_out = (rot == 0) ? carry_in : ((val >> 31) & 1);
        return val;
    }

    const std::uint32_t rm = regs[op2_field & 0xF];
    const std::uint32_t shift_type = (op2_field >> 5) & 0x3;

    // Register-specified shift (bit 4 set): the amount is the low byte of Rs and
    // the >=32 cases have their own carry-out rules.
    if (op2_field & 0x10) {
        const std::uint32_t amt = regs[(op2_field >> 8) & 0xF] & 0xFF;
        if (amt == 0) {
            *carry_out = carry_in;
            return rm;
        }
        switch (shift_type) {
        case 0: // LSL
            if (amt < 32) { *carry_out = (rm >> (32 - amt)) & 1; return rm << amt; }
            if (amt == 32) { *carry_out = rm & 1; return 0; }
            *carry_out = false; return 0;
        case 1: // LSR
            if (amt < 32) { *carry_out = (rm >> (amt - 1)) & 1; return rm >> amt; }
            if (amt == 32) { *carry_out = (rm >> 31) & 1; return 0; }
            *carry_out = false; return 0;
        case 2: // ASR
            if (amt < 32) { *carry_out = (rm >> (amt - 1)) & 1; return (std::uint32_t)((std::int32_t)rm >> amt); }
            *carry_out = (rm >> 31) & 1; return (rm & N_BIT) ? 0xFFFFFFFF : 0;
        default: { // ROR
            const std::uint32_t a = amt & 0x1F;
            if (a == 0) { *carry_out = (rm >> 31) & 1; return rm; } // amount a non-zero multiple of 32
            *carry_out = (rm >> (a - 1)) & 1;
            return (rm >> a) | (rm << (32 - a));
        }
        }
    }

    const std::uint32_t amount = (op2_field >> 7) & 0x1F; // immediate shift amount

    switch (shift_type) {
    case 0: // LSL
        if (amount == 0) {
            *carry_out = carry_in;
            return rm;
        }
        *carry_out = (rm >> (32 - amount)) & 1;
        return rm << amount;
    case 1: // LSR (amount 0 means 32)
        if (amount == 0) {
            *carry_out = (rm >> 31) & 1;
            return 0;
        }
        *carry_out = (rm >> (amount - 1)) & 1;
        return rm >> amount;
    case 2: // ASR (amount 0 means 32)
        if (amount == 0) {
            *carry_out = (rm >> 31) & 1;
            return (rm & N_BIT) ? 0xFFFFFFFF : 0;
        }
        *carry_out = (rm >> (amount - 1)) & 1;
        return (std::uint32_t)((std::int32_t)rm >> amount);
    default:  // ROR / RRX (amount 0 means RRX)
        if (amount == 0) { // RRX
            *carry_out = rm & 1;
            return (rm >> 1) | (carry_in ? N_BIT : 0);
        }
        *carry_out = (rm >> (amount - 1)) & 1;
        return (rm >> amount) | (rm << (32 - amount));
    }
}

// Apply one data-processing instruction to a golden state. Returns the expected
// post-state. Mirrors ARM semantics for the 16 DP opcodes (no PC writes, no
// S+Rd==15 SPSR restore -- the generator never emits those).
cpu_state golden_data_processing(std::uint32_t inst, const cpu_state &in) {
    cpu_state out = in;
    out.reg[15] = in.reg[15] + 4; // PC advances one ARM instruction

    const std::uint32_t cond = inst >> 28;
    if (!cond_passed(cond, in.cpsr)) {
        return out; // condition failed: only PC advanced
    }

    const bool is_imm = (inst >> 25) & 1;
    const std::uint32_t opcode = (inst >> 21) & 0xF;
    const bool S = (inst >> 20) & 1;
    const std::uint32_t rn = (inst >> 16) & 0xF;
    const std::uint32_t rd = (inst >> 12) & 0xF;
    const std::uint32_t op2_field = inst & 0xFFF;

    const bool cin = (in.cpsr & C_BIT) != 0;
    bool shifter_carry = cin;
    const std::uint32_t b = golden_shifter(op2_field, is_imm, in.reg, cin, &shifter_carry);
    const std::uint32_t a = in.reg[rn];

    std::uint32_t result = 0;
    bool write_rd = true;
    bool logical = true;
    bool carry = cin, overflow = (in.cpsr & V_BIT) != 0;

    switch (opcode) {
    case 0x0: result = a & b; break;                                   // AND
    case 0x1: result = a ^ b; break;                                   // EOR
    case 0x2: result = golden_addc(a, ~b, 1, &carry, &overflow); logical = false; break;       // SUB
    case 0x3: result = golden_addc(~a, b, 1, &carry, &overflow); logical = false; break;       // RSB
    case 0x4: result = golden_addc(a, b, 0, &carry, &overflow); logical = false; break;        // ADD
    case 0x5: result = golden_addc(a, b, cin, &carry, &overflow); logical = false; break;      // ADC
    case 0x6: result = golden_addc(a, ~b, cin, &carry, &overflow); logical = false; break;     // SBC
    case 0x7: result = golden_addc(~a, b, cin, &carry, &overflow); logical = false; break;     // RSC
    case 0x8: result = a & b; write_rd = false; break;                 // TST
    case 0x9: result = a ^ b; write_rd = false; break;                 // TEQ
    case 0xA: result = golden_addc(a, ~b, 1, &carry, &overflow); logical = false; write_rd = false; break; // CMP
    case 0xB: result = golden_addc(a, b, 0, &carry, &overflow); logical = false; write_rd = false; break;  // CMN
    case 0xC: result = a | b; break;                                   // ORR
    case 0xD: result = b; break;                                       // MOV
    case 0xE: result = a & ~b; break;                                  // BIC
    case 0xF: result = ~b; break;                                      // MVN
    default: break;
    }

    if (write_rd) {
        out.reg[rd] = result;
    }

    if (S) {
        std::uint32_t cpsr = out.cpsr & ~(N_BIT | Z_BIT | C_BIT | V_BIT);
        if (result & N_BIT) cpsr |= N_BIT;
        if (result == 0) cpsr |= Z_BIT;
        if (logical) {
            if (shifter_carry) cpsr |= C_BIT;
            cpsr |= (in.cpsr & V_BIT); // V unchanged for logical
        } else {
            if (carry) cpsr |= C_BIT;
            if (overflow) cpsr |= V_BIT;
        }
        out.cpsr = cpsr;
    }

    return out;
}

// ---------------------------------------------------------------------------
// Random instruction + state generation
// ---------------------------------------------------------------------------
struct rng {
    std::mt19937 e;
    explicit rng(std::uint32_t seed)
        : e(seed) {
    }
    std::uint32_t u32() { return e(); }
    std::uint32_t range(std::uint32_t n) { return e() % n; }
    bool flip() { return e() & 1; }
};

std::uint32_t random_normal_f32(rng &r) {
    // Keep most products away from overflow/underflow so the host envelope is
    // exercised heavily, while still varying signs and every significand bit.
    const std::uint32_t sign = r.u32() & 0x80000000u;
    const std::uint32_t exponent = 80u + r.range(96u);
    return sign | (exponent << 23) | (r.u32() & 0x007FFFFFu);
}

std::uint32_t run_vfp_mac_differential(diff_env &env_a, diff_env &env_b,
    dyncom_core &core_a, dyncom_core &core_b, std::uint32_t base_seed,
    std::uint32_t count) {
    struct mac_op {
        const char *name;
        std::uint32_t inst;
    };
    // vmla/vmls/vnmla/vnmls.f32 s0, s1, s2 (ARM state, AL condition).
    static constexpr mac_op ops[] = {
        { "vmla.f32", 0xEE000A81u },
        { "vmls.f32", 0xEE000AC1u },
        { "vnmla.f32", 0xEE100AC1u },
        { "vnmls.f32", 0xEE100A81u },
    };

    const std::uint32_t cases = count < 50000u ? count : 50000u;
    std::uint32_t failures = 0;
    vfp_reset_single_host_fast_hits_for_test();

    for (std::uint32_t i = 0; i < cases && failures < 20; ++i) {
        const std::uint32_t case_seed = base_seed ^ (0x9E3779B9u * (i + 1u));
        rng r(case_seed);
        const std::uint32_t accumulator = random_normal_f32(r);
        const std::uint32_t multiplicand = random_normal_f32(r);
        const std::uint32_t multiplier = random_normal_f32(r);

        for (const mac_op &op : ops) {
            std::memcpy(env_a.mem.data(), &op.inst, 4);
            std::memcpy(env_b.mem.data(), &op.inst, 4);
            core_a.imb_range(0, 8);
            core_b.imb_range(0, 8);

            for (dyncom_core *core : { &core_a, &core_b }) {
                core->set_cpsr(0x10); // USER mode, ARM state
                core->set_pc(0);
                core->set_fpscr(0);   // RN, gradual underflow, propagated NaNs
                core->set_vfp(0, accumulator);
                core->set_vfp(1, multiplicand);
                core->set_vfp(2, multiplier);
            }

            vfp_set_single_host_fast_for_test(false);
            core_a.run(1);
            vfp_set_single_host_fast_for_test(true);
            core_b.run(1);

            const std::uint32_t slow = core_a.get_vfp(0);
            const std::uint32_t fast = core_b.get_vfp(0);
            // IXC is excluded: the host fast path trades the INEXACT cumulative
            // flag for speed, uniformly across every operation it handles.
            constexpr std::uint32_t IXC = 0x10u;
            const std::uint32_t slow_fpscr = core_a.get_fpscr() & ~IXC;
            const std::uint32_t fast_fpscr = core_b.get_fpscr() & ~IXC;
            if (slow != fast || slow_fpscr != fast_fpscr) {
                std::printf("[DIVERGENCE] %s host-fast != softfloat seed=%u "
                            "a=%08X n=%08X m=%08X slow=%08X fast=%08X "
                            "slow_fpscr=%08X fast_fpscr=%08X\n",
                    op.name, case_seed, accumulator, multiplicand,
                    multiplier, slow, fast, slow_fpscr, fast_fpscr);
                ++failures;
                if (failures >= 20)
                    break;
            }
        }
    }

    const std::uint64_t hits = vfp_single_host_fast_hits_for_test();
    if (hits == 0) {
        std::printf("[HARNESS BUG] VFP MAC host-fast envelope was never exercised\n");
        ++failures;
    } else {
        std::printf("dyncom_difftest: VFP MAC host-fast %llu hits across %u randomized inputs\n",
            static_cast<unsigned long long>(hits), cases);
    }
    vfp_set_single_host_fast_for_test(true);
    return failures;
}

std::uint32_t random_edge_f32(rng &r) {
    const std::uint32_t sign = r.u32() & 0x80000000u;
    const std::uint32_t mantissa = r.u32() & 0x007FFFFFu;
    switch (r.range(12)) {
    case 0: return sign;                                               // +-0
    case 1: return sign | (mantissa | 1u);                             // denormal
    case 2: return sign | 0x7F800000u;                                 // +-inf
    case 3: return sign | 0x7FC00000u | (mantissa & 0x003FFFFFu);      // qNaN
    case 4: return sign | 0x7F800000u | ((mantissa & 0x003FFFFFu) | 1u); // sNaN
    case 5: {                                                          // overflow/underflow edges
        const std::uint32_t exponent = r.flip() ? 1u + r.range(24u) : 230u + r.range(24u);
        return sign | (exponent << 23) | mantissa;
    }
    case 6: {                                                          // small integers
        const float value = static_cast<float>(static_cast<std::int32_t>(r.range(4001u)) - 2000);
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }
    case 7: return r.u32();                                            // raw bits / integers
    case 8: {                                                          // conversion range edges
        static constexpr std::uint32_t edges[] = { 0x4F000000u, 0xCF000000u, 0x4F7FFFFFu, 0x4F800000u,
            0x4EFFFFFFu, 0xCEFFFFFFu, 0x3F000000u, 0xBF000000u, 0x3F7FFFFFu, 0xBF7FFFFFu, 0x3F800000u };
        return edges[r.range(sizeof(edges) / sizeof(edges[0]))];
    }
    default: {
        const std::uint32_t exponent = 1u + r.range(254u);
        return sign | (exponent << 23) | mantissa;
    }
    }
}

std::uint32_t random_fpscr(rng &r) {
    if (r.range(4) != 0)
        return 0;
    std::uint32_t fpscr = 0;
    fpscr |= r.range(4) << 22;                 // RMode
    if (r.flip()) fpscr |= 1u << 24;           // FZ
    if (r.flip()) fpscr |= 1u << 25;           // DN
    if (r.range(4) == 0) fpscr |= 1u << (8 + r.range(5)); // a trap enable
    if (r.flip()) fpscr |= r.range(8) << 16;   // LEN
    return fpscr;
}

// Every single-precision CDP op, fast path vs softfloat, over edge-heavy inputs
// and random FPSCR modes. Encodings compute s0 = s1 op s2 (EXT ops: s0 = op s2);
// vector variants retarget the destination to s8 so LEN takes effect.
std::uint32_t run_vfp_single_differential(diff_env &env_a, diff_env &env_b,
    dyncom_core &core_a, dyncom_core &core_b, std::uint32_t base_seed,
    std::uint32_t count) {
    struct single_op {
        const char *name;
        std::uint32_t inst;
        bool vector_capable;
    };
    static constexpr single_op ops[] = {
        { "vmla.f32", 0xEE000A81u, true }, { "vmls.f32", 0xEE000AC1u, true },
        { "vnmls.f32", 0xEE100A81u, true }, { "vnmla.f32", 0xEE100AC1u, true },
        { "vmul.f32", 0xEE200A81u, true }, { "vnmul.f32", 0xEE200AC1u, true },
        { "vadd.f32", 0xEE300A81u, true }, { "vsub.f32", 0xEE300AC1u, true },
        { "vdiv.f32", 0xEE800A81u, true },
        { "vmov.f32", 0xEEB00A41u, true }, { "vabs.f32", 0xEEB00AC1u, true },
        { "vneg.f32", 0xEEB10A41u, true }, { "vsqrt.f32", 0xEEB10AC1u, true },
        { "vcmp.f32", 0xEEB40A41u, false }, { "vcmpe.f32", 0xEEB40AC1u, false },
        { "vcmp.f32 #0", 0xEEB50A40u, false }, { "vcmpe.f32 #0", 0xEEB50AC0u, false },
        { "vcvt.f32.u32", 0xEEB80A41u, false }, { "vcvt.f32.s32", 0xEEB80AC1u, false },
        { "vcvtr.u32.f32", 0xEEBC0A41u, false }, { "vcvt.u32.f32", 0xEEBC0AC1u, false },
        { "vcvtr.s32.f32", 0xEEBD0A41u, false }, { "vcvt.s32.f32", 0xEEBD0AC1u, false },
    };
    constexpr std::uint32_t VD_S8 = 4u << 12;
    constexpr std::uint32_t IXC = 0x10u;

    const std::uint32_t cases = count < 20000u ? count : 20000u;
    std::uint32_t failures = 0;
    vfp_reset_single_host_fast_hits_for_test();

    for (const single_op &op : ops) {
        for (std::uint32_t i = 0; i < cases && failures < 20; ++i) {
            const std::uint32_t case_seed = base_seed ^ (0x85EBCA6Bu * (i + 1u)) ^ op.inst;
            rng r(case_seed);
            std::uint32_t regs[32];
            for (std::uint32_t &reg : regs)
                reg = random_edge_f32(r);
            if (r.range(4) == 0)
                regs[2] = r.flip() ? regs[1] : (regs[1] ^ 0x80000000u); // exact cancellation
            const std::uint32_t fpscr = random_fpscr(r);
            std::uint32_t inst = op.inst;
            if (op.vector_capable && r.range(4) == 0)
                inst |= VD_S8;

            std::memcpy(env_a.mem.data(), &inst, 4);
            std::memcpy(env_b.mem.data(), &inst, 4);
            core_a.imb_range(0, 8);
            core_b.imb_range(0, 8);
            for (dyncom_core *core : { &core_a, &core_b }) {
                core->set_cpsr(0x10);
                core->set_pc(0);
                core->set_fpscr(fpscr);
                for (int reg = 0; reg < 32; ++reg)
                    core->set_vfp(reg, regs[reg]);
            }

            vfp_set_single_host_fast_for_test(false);
            core_a.run(1);
            vfp_set_single_host_fast_for_test(true);
            core_b.run(1);

            bool same = (core_a.get_fpscr() & ~IXC) == (core_b.get_fpscr() & ~IXC);
            int bad_reg = -1;
            for (int reg = 0; reg < 32 && same; ++reg) {
                if (core_a.get_vfp(reg) != core_b.get_vfp(reg)) {
                    same = false;
                    bad_reg = reg;
                }
            }
            if (!same) {
                std::printf("[DIVERGENCE] %s host-fast != softfloat seed=%u inst=%08X fpscr=%08X "
                            "s0=%08X s1=%08X s2=%08X reg=%d slow=%08X fast=%08X "
                            "slow_fpscr=%08X fast_fpscr=%08X\n",
                    op.name, case_seed, inst, fpscr, regs[0], regs[1], regs[2], bad_reg,
                    bad_reg >= 0 ? core_a.get_vfp(bad_reg) : 0u, bad_reg >= 0 ? core_b.get_vfp(bad_reg) : 0u,
                    core_a.get_fpscr(), core_b.get_fpscr());
                ++failures;
            }
        }
    }

    const std::uint64_t hits = vfp_single_host_fast_hits_for_test();
    if (hits == 0) {
        std::printf("[HARNESS BUG] VFP single host-fast envelope was never exercised\n");
        ++failures;
    } else {
        std::printf("dyncom_difftest: VFP single host-fast %llu hits across %u ops x %u inputs\n",
            static_cast<unsigned long long>(hits), static_cast<unsigned>(sizeof(ops) / sizeof(ops[0])), cases);
    }
    vfp_set_single_host_fast_for_test(true);
    return failures;
}

std::uint32_t benchmark_vfp_mac(diff_env &env_a, diff_env &env_b,
    dyncom_core &core_a, dyncom_core &core_b) {
    constexpr std::uint32_t inst = 0xEE000A81u; // vmla.f32 s0, s1, s2
    constexpr std::uint32_t instructions = 8192;
    constexpr std::uint32_t rounds = 20;
    static_assert(instructions * sizeof(inst) <= MEM_SIZE);

    for (std::uint32_t offset = 0; offset < instructions * sizeof(inst); offset += sizeof(inst)) {
        std::memcpy(env_a.mem.data() + offset, &inst, sizeof(inst));
        std::memcpy(env_b.mem.data() + offset, &inst, sizeof(inst));
    }
    core_a.imb_range(0, instructions * sizeof(inst));
    core_b.imb_range(0, instructions * sizeof(inst));

    auto prepare = [](dyncom_core &core) {
        core.set_cpsr(0x10);
        core.set_pc(0);
        core.set_fpscr(0);
        core.set_vfp(0, 0x3F800000u); // 1.0
        core.set_vfp(1, 0x35800000u); // 2^-20
        core.set_vfp(2, 0x3F800000u); // 1.0
    };
    using clock = std::chrono::steady_clock;
    std::chrono::nanoseconds slow_time{ 0 }, fast_time{ 0 };
    vfp_reset_single_host_fast_hits_for_test();

    for (std::uint32_t round = 0; round < rounds; ++round) {
        prepare(core_a);
        vfp_set_single_host_fast_for_test(false);
        const auto slow_start = clock::now();
        core_a.run(instructions);
        slow_time += clock::now() - slow_start;

        prepare(core_b);
        vfp_set_single_host_fast_for_test(true);
        const auto fast_start = clock::now();
        core_b.run(instructions);
        fast_time += clock::now() - fast_start;
    }

    const std::uint32_t slow = core_a.get_vfp(0);
    const std::uint32_t fast = core_b.get_vfp(0);
    const std::uint64_t hits = vfp_single_host_fast_hits_for_test();
    vfp_set_single_host_fast_for_test(true);
    if (slow != fast || hits != static_cast<std::uint64_t>(instructions) * rounds) {
        std::printf("[HARNESS BUG] VFP MAC benchmark mismatch slow=%08X fast=%08X "
                    "hits=%llu expected=%u\n",
            slow, fast, static_cast<unsigned long long>(hits), instructions * rounds);
        return 1;
    }

    const double slow_ms = std::chrono::duration<double, std::milli>(slow_time).count();
    const double fast_ms = std::chrono::duration<double, std::milli>(fast_time).count();
    std::printf("dyncom_difftest: VFP MAC microbenchmark soft=%.2fms host-fast=%.2fms (%.2fx)\n",
        slow_ms, fast_ms, slow_ms / fast_ms);
    return 0;
}

// A random data-processing instruction. cond is AL most of the time but
// sometimes a real condition (to exercise the conditional path). Operand
// registers are kept out of R15 (PC) so there are no PC-as-operand / PC-write
// edge cases -- those belong in a dedicated edge corpus.
std::uint32_t gen_data_processing(rng &r) {
    const std::uint32_t cond = (r.range(4) == 0) ? r.range(14) : 0xE; // 0..13 or AL
    std::uint32_t opcode = r.range(16);
    const bool is_imm = r.flip();
    bool S = r.flip();
    if (opcode >= 0x8 && opcode <= 0xB) {
        S = true; // TST/TEQ/CMP/CMN always set flags
    }
    const std::uint32_t rn = r.range(15);  // 0..14
    const std::uint32_t rd = r.range(15);  // 0..14 (never PC)

    std::uint32_t op2;
    if (is_imm) {
        op2 = (r.range(16) << 8) | r.range(256); // rotate(4) + imm8(8)
    } else {
        const std::uint32_t rm = r.range(15);     // 0..14
        const std::uint32_t shtype = r.range(4);
        if (r.flip()) {
            // Register-specified shift: bit4 = 1, amount = Rs[11:8] (0..14).
            const std::uint32_t rs = r.range(15);
            op2 = (rs << 8) | (shtype << 5) | (1u << 4) | rm;
        } else {
            const std::uint32_t amount = r.range(32);
            op2 = (amount << 7) | (shtype << 5) | rm; // bit4 = 0 -> immediate shift
        }
    }

    return (cond << 28) | (0u << 26) | ((is_imm ? 1u : 0u) << 25) | (opcode << 21) | ((S ? 1u : 0u) << 20) | (rn << 16) | (rd << 12) | op2;
}

cpu_state gen_state(rng &r) {
    cpu_state s{};
    for (int i = 0; i < 15; i++) {
        s.reg[i] = r.u32();
    }
    s.reg[15] = 0; // PC at the instruction under test
    // USER mode, ARM state, IRQ/FIQ disabled; random NZCV.
    s.cpsr = 0x10 | (0xF0000000u & r.u32());
    return s;
}

// ---------------------------------------------------------------------------
// Load/store (single data transfer: LDR/STR/LDRB/STRB, immediate offset)
// ---------------------------------------------------------------------------
// Two pages, so a block transfer can be made to straddle the boundary at
// 0x2000 -- the only way to exercise the LDM/STM page cursor's re-resolve path.
constexpr std::uint32_t LS_DATA_LO = 0x1000;
constexpr std::uint32_t LS_DATA_HI = 0x3000;
constexpr std::uint32_t LS_PAGE_EDGE = 0x2000;     // page boundary inside the window
constexpr std::uint32_t LS_DATA_BASE = 0x1800;     // base register points here

// Generate a single-data-transfer instruction whose base register is pointed
// into the data window so the access always lands in mapped memory. Word
// accesses keep an aligned offset (unaligned word rotation belongs in a later
// edge corpus). Returns the encoding; sets init.reg[Rn] = base.
std::uint32_t gen_load_store(rng &r, cpu_state &init) {
    const std::uint32_t cond = (r.range(4) == 0) ? r.range(14) : 0xE;
    const std::uint32_t P = r.flip() ? 1 : 0;
    const std::uint32_t U = r.flip() ? 1 : 0;
    const std::uint32_t B = r.flip() ? 1 : 0;            // 1 = byte, 0 = word
    const std::uint32_t W = (P == 1) ? (r.flip() ? 1 : 0) : 0; // post-index: no W (would be LDRT)
    const std::uint32_t L = r.flip() ? 1 : 0;            // 1 = load, 0 = store

    const std::uint32_t rn = r.range(15);                // base, never PC
    std::uint32_t rd = r.range(15);
    while (rd == rn) {
        rd = r.range(15);                                // base==dest writeback is unpredictable
    }

    init.reg[rn] = LS_DATA_BASE;

    const bool reg_off = r.flip();
    if (reg_off) {
        // Scaled-register offset (I=1), LSL-scaled so a word access stays
        // aligned; Rm holds a small value (!= base) so the address stays in the
        // window. This is the classic [Rn, Rm, LSL #k] array-index form.
        std::uint32_t rm = r.range(15);
        while (rm == rn) {
            rm = r.range(15);
        }
        const std::uint32_t shamt = (B == 0) ? 2 : (r.flip() ? 0 : 1); // word: <<2 (aligned)
        init.reg[rm] = r.range(0x40);                    // 0..0x3F -> offset <= 0xFC
        const std::uint32_t off_field = (shamt << 7) | (0u << 5) | rm; // LSL, bit4=0
        return (cond << 28) | (0x1u << 26) | (1u << 25) | (P << 24) | (U << 23) | (B << 22) | (W << 21) | (L << 20) | (rn << 16) | (rd << 12) | off_field;
    }

    std::uint32_t offset = r.range(0x100);               // small immediate, stays in window
    if (B == 0) {
        offset &= ~0x3u;                                 // word: aligned
    }

    return (cond << 28) | (0x1u << 26) | (0u << 25) | (P << 24) | (U << 23) | (B << 22) | (W << 21) | (L << 20) | (rn << 16) | (rd << 12) | offset;
}

// Golden model for single data transfer, operating on a memory image.
cpu_state golden_load_store(std::uint32_t inst, const cpu_state &in, std::uint8_t *mem) {
    cpu_state out = in;
    out.reg[15] = in.reg[15] + 4;

    const std::uint32_t cond = inst >> 28;
    if (!cond_passed(cond, in.cpsr)) {
        return out;
    }

    const std::uint32_t P = (inst >> 24) & 1;
    const std::uint32_t U = (inst >> 23) & 1;
    const std::uint32_t B = (inst >> 22) & 1;
    const std::uint32_t W = (inst >> 21) & 1;
    const std::uint32_t L = (inst >> 20) & 1;
    const std::uint32_t rn = (inst >> 16) & 0xF;
    const std::uint32_t rd = (inst >> 12) & 0xF;

    std::uint32_t offset;
    if ((inst >> 25) & 1) {
        // Scaled-register offset (same shift forms as a data-processing
        // immediate shift, but no carry-out is needed for an address).
        const std::uint32_t rm = in.reg[inst & 0xF];
        const std::uint32_t shtype = (inst >> 5) & 0x3;
        const std::uint32_t shamt = (inst >> 7) & 0x1F;
        switch (shtype) {
        case 0: offset = shamt ? (rm << shamt) : rm; break;                                   // LSL (#0 = Rm)
        case 1: offset = shamt ? (rm >> shamt) : 0; break;                                     // LSR (#0 = #32 -> 0)
        case 2: offset = shamt ? (std::uint32_t)((std::int32_t)rm >> shamt)
                               : ((rm & N_BIT) ? 0xFFFFFFFF : 0); break;                       // ASR (#0 = #32)
        default: offset = shamt ? ((rm >> shamt) | (rm << (32 - shamt)))
                                : (((in.cpsr & C_BIT) ? N_BIT : 0) | (rm >> 1)); break;        // ROR / RRX
        }
    } else {
        offset = inst & 0xFFF;
    }

    const std::uint32_t base = in.reg[rn];
    const std::uint32_t off_applied = U ? (base + offset) : (base - offset);
    const std::uint32_t addr = P ? off_applied : base;

    if (L) {
        std::uint32_t val;
        if (B) {
            val = mem[addr];
        } else {
            std::memcpy(&val, mem + addr, 4);
        }
        out.reg[rd] = val;
    } else {
        if (B) {
            mem[addr] = static_cast<std::uint8_t>(in.reg[rd]);
        } else {
            std::uint32_t v = in.reg[rd];
            std::memcpy(mem + addr, &v, 4);
        }
    }

    if (!P) {
        out.reg[rn] = off_applied; // post-indexed always writes back
    } else if (W) {
        out.reg[rn] = off_applied; // pre-indexed with W
    }

    return out;
}

// ---------------------------------------------------------------------------
// Block transfer (LDM/STM) -- the heaviest user of the inline memory accessors
// ---------------------------------------------------------------------------
// Generate an LDM/STM whose base points into the data window; the register list
// is a non-empty subset of r0..r14 excluding the base (so writeback / base-in-
// list edge cases don't apply) and excluding PC (no branch). S (PSR/user-bank)
// is always 0.
std::uint32_t gen_ldm_stm(rng &r, cpu_state &init) {
    const std::uint32_t cond = (r.range(4) == 0) ? r.range(14) : 0xE;
    const std::uint32_t P = r.flip() ? 1 : 0;
    const std::uint32_t U = r.flip() ? 1 : 0;
    const std::uint32_t W = r.flip() ? 1 : 0;
    const std::uint32_t L = r.flip() ? 1 : 0;
    const std::uint32_t rn = r.range(15); // base, 0..14

    std::uint32_t list = 0;
    while (list == 0) {
        list = (r.u32() & 0x7FFF) & ~(1u << rn); // bits 0..14, exclude base
    }

    // A 15-register transfer spans at most 60 bytes, so parking the base in the
    // middle of a page means every run stays inside it and the cursor's
    // page-crossing branch is never taken. Half the cases put the base within
    // +/-64 bytes of the boundary instead, which makes the run straddle it.
    if (r.flip()) {
        init.reg[rn] = LS_PAGE_EDGE + (static_cast<std::uint32_t>(r.range(33)) - 16) * 4;
    } else {
        init.reg[rn] = LS_DATA_BASE;
    }
    return (cond << 28) | (0x4u << 25) | (P << 24) | (U << 23) | (0u << 22) | (W << 21) | (L << 20) | (rn << 16) | list;
}

cpu_state golden_ldm_stm(std::uint32_t inst, const cpu_state &in, std::uint8_t *mem) {
    cpu_state out = in;
    out.reg[15] = in.reg[15] + 4;

    const std::uint32_t cond = inst >> 28;
    if (!cond_passed(cond, in.cpsr)) {
        return out;
    }

    const std::uint32_t P = (inst >> 24) & 1;
    const std::uint32_t U = (inst >> 23) & 1;
    const std::uint32_t W = (inst >> 21) & 1;
    const std::uint32_t L = (inst >> 20) & 1;
    const std::uint32_t rn = (inst >> 16) & 0xF;
    const std::uint32_t list = inst & 0x7FFF; // bits 0..14 (PC excluded by gen)
    const std::uint32_t n = static_cast<std::uint32_t>(std::popcount(list));
    const std::uint32_t base = in.reg[rn];

    // Lowest-numbered register always goes to the lowest address.
    std::uint32_t addr = U ? (P ? base + 4 : base) : (P ? base - 4 * n : base - 4 * (n - 1));

    for (std::uint32_t i = 0; i < 15; i++) {
        if (!(list & (1u << i))) {
            continue;
        }
        if (L) {
            std::uint32_t v;
            std::memcpy(&v, mem + addr, 4);
            out.reg[i] = v;
        } else {
            std::uint32_t v = in.reg[i];
            std::memcpy(mem + addr, &v, 4);
        }
        addr += 4;
    }

    if (W) {
        out.reg[rn] = U ? base + 4 * n : base - 4 * n;
    }

    return out;
}

// ---------------------------------------------------------------------------
// Halfword / signed transfers (LDRH/STRH/LDRSB/LDRSH, immediate offset)
// ---------------------------------------------------------------------------
std::uint32_t gen_halfword(rng &r, cpu_state &init) {
    const std::uint32_t cond = (r.range(4) == 0) ? r.range(14) : 0xE;
    const std::uint32_t P = r.flip() ? 1 : 0;
    const std::uint32_t U = r.flip() ? 1 : 0;
    const std::uint32_t W = (P == 1) ? (r.flip() ? 1 : 0) : 0;

    std::uint32_t L, S, H;
    switch (r.range(4)) {
    case 0: L = 1; S = 0; H = 1; break; // LDRH
    case 1: L = 0; S = 0; H = 1; break; // STRH
    case 2: L = 1; S = 1; H = 1; break; // LDRSH
    default: L = 1; S = 1; H = 0; break; // LDRSB (byte)
    }

    const std::uint32_t rn = r.range(15);
    std::uint32_t rd = r.range(15);
    while (rd == rn) {
        rd = r.range(15);
    }

    std::uint32_t offset = r.range(0x40);
    if (H == 1) {
        offset &= ~1u; // halfword aligned
    }
    init.reg[rn] = LS_DATA_BASE;

    const std::uint32_t immH = (offset >> 4) & 0xF;
    const std::uint32_t immL = offset & 0xF;
    return (cond << 28) | (0u << 25) | (P << 24) | (U << 23) | (1u << 22) | (W << 21) | (L << 20) | (rn << 16) | (rd << 12) | (immH << 8) | (1u << 7) | (S << 6) | (H << 5) | (1u << 4) | immL;
}

cpu_state golden_halfword(std::uint32_t inst, const cpu_state &in, std::uint8_t *mem) {
    cpu_state out = in;
    out.reg[15] = in.reg[15] + 4;

    const std::uint32_t cond = inst >> 28;
    if (!cond_passed(cond, in.cpsr)) {
        return out;
    }

    const std::uint32_t P = (inst >> 24) & 1;
    const std::uint32_t U = (inst >> 23) & 1;
    const std::uint32_t W = (inst >> 21) & 1;
    const std::uint32_t L = (inst >> 20) & 1;
    const std::uint32_t S = (inst >> 6) & 1;
    const std::uint32_t H = (inst >> 5) & 1;
    const std::uint32_t rn = (inst >> 16) & 0xF;
    const std::uint32_t rd = (inst >> 12) & 0xF;
    const std::uint32_t offset = (((inst >> 8) & 0xF) << 4) | (inst & 0xF);

    const std::uint32_t base = in.reg[rn];
    const std::uint32_t off_applied = U ? (base + offset) : (base - offset);
    const std::uint32_t addr = P ? off_applied : base;

    if (L) {
        if (!H) { // LDRSB
            out.reg[rd] = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(mem[addr])));
        } else if (S) { // LDRSH
            std::uint16_t h;
            std::memcpy(&h, mem + addr, 2);
            out.reg[rd] = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
        } else { // LDRH
            std::uint16_t h;
            std::memcpy(&h, mem + addr, 2);
            out.reg[rd] = h;
        }
    } else { // STRH
        std::uint16_t h = static_cast<std::uint16_t>(in.reg[rd]);
        std::memcpy(mem + addr, &h, 2);
    }

    if (!P) {
        out.reg[rn] = off_applied;
    } else if (W) {
        out.reg[rn] = off_applied;
    }

    return out;
}

// ---------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------
void dump_state(const char *tag, const cpu_state &s) {
    std::printf("  %s:", tag);
    for (int i = 0; i < 16; i++) {
        std::printf(" r%d=%08X", i, s.reg[i]);
    }
    std::printf(" cpsr=%08X\n", s.cpsr);
}

bool report_mismatch(const char *what, std::uint32_t inst, std::uint32_t seed,
    const cpu_state &expect, const cpu_state &got) {
    std::printf("[DIVERGENCE] %s  inst=%08X seed=%u\n", what, inst, seed);
    dump_state("expect", expect);
    dump_state("got   ", got);
    return false;
}


void push32(std::vector<std::uint8_t> &v, std::uint32_t w) {
    v.push_back(static_cast<std::uint8_t>(w));
    v.push_back(static_cast<std::uint8_t>(w >> 8));
    v.push_back(static_cast<std::uint8_t>(w >> 16));
    v.push_back(static_cast<std::uint8_t>(w >> 24));
}

void push16(std::vector<std::uint8_t> &v, std::uint16_t w) {
    v.push_back(static_cast<std::uint8_t>(w));
    v.push_back(static_cast<std::uint8_t>(w >> 8));
}

// ---------------------------------------------------------------------------
// Program-level differential: dyncom vs dynarmic
// ---------------------------------------------------------------------------
// The golden-model phase above executes ONE instruction per case, which cannot
// reach anything that only exists at block-translation time -- the block cache,
// its direct-mapped L1, the ASID tag, or the loop accelerator. This phase runs
// whole programs and uses dynarmic as an independent oracle instead.
//
// Protocol notes (established by measurement, see the spike commit):
//  * dynarmic checks its tick budget at block granularity, so run(n) executes
//    at least a whole block. Programs therefore end in a `b .` self-branch and
//    get a budget larger than they need; both backends end up spinning on the
//    same PC with identical state.
//  * The backends disagree on whether the Thumb bit is folded into r15 while
//    agreeing on CPSR bit 5. Bit 0 is never part of a Thumb address, so it is
//    normalised away.
//  * FPSCR is compared with IXC masked out: the VFP host fast path documents
//    that it does not raise the inexact flag.
//  * dynarmic hands some instructions to its own embedded dyncom. Such a case
//    would be dyncom-vs-dyncom, so the fallback counter must read zero.

constexpr std::uint32_t ARENA_MEM_SIZE = 0x40000; // 256 KB
constexpr std::uint32_t PROG_DATA_LO = 0x8000;    // two pages of data
constexpr std::uint32_t PROG_DATA_HI = 0xA000;
constexpr std::uint32_t PROG_DATA_PTR = 0x9000;   // pointer regs start on the page edge
constexpr std::uint32_t PROG_CODE_LO = 0x10000;
// Entry blocks are indexed by `pc & 2047` (block_l1_index with asid 0), so a
// 2048-byte stride makes every arena program collide in the same L1 slot.
constexpr std::uint32_t PROG_CODE_STRIDE = 2048;

struct backend_env {
    std::vector<std::uint8_t> mem;
    std::unique_ptr<exclusive_monitor> monitor;
    std::unique_ptr<core> cpu;
    const char *name;
    std::uint64_t exceptions = 0;
    exception_type last_exception = exception_type_unk;
    std::uint32_t last_exception_pc = 0;
    std::uint64_t syscalls = 0;

    backend_env()
        : mem(ARENA_MEM_SIZE, 0) {
    }
};

void wire_backend(backend_env &e) {
    std::uint8_t *base = e.mem.data();
    core *cp = e.cpu.get();

    auto seed_tlb = [cp, base](std::uint32_t addr) {
        const std::uint32_t page = addr & ~PAGE_MASK;
        cp->set_tlb_page(page, base + page, prot_read_write_exec);
    };

    cp->read_code = [base, seed_tlb](const address a, std::uint32_t *r) -> bool {
        if (a + 4 > ARENA_MEM_SIZE) return false;
        std::memcpy(r, base + a, 4);
        seed_tlb(a);
        return true;
    };
    cp->read_8bit = [base, seed_tlb](const address a, std::uint8_t *r) -> bool {
        if (a >= ARENA_MEM_SIZE) return false;
        *r = base[a]; seed_tlb(a); return true;
    };
    cp->read_16bit = [base, seed_tlb](const address a, std::uint16_t *r) -> bool {
        if (a + 2 > ARENA_MEM_SIZE) return false;
        std::memcpy(r, base + a, 2); seed_tlb(a); return true;
    };
    cp->read_32bit = [base, seed_tlb](const address a, std::uint32_t *r) -> bool {
        if (a + 4 > ARENA_MEM_SIZE) return false;
        std::memcpy(r, base + a, 4); seed_tlb(a); return true;
    };
    cp->read_64bit = [base, seed_tlb](const address a, std::uint64_t *r) -> bool {
        if (a + 8 > ARENA_MEM_SIZE) return false;
        std::memcpy(r, base + a, 8); seed_tlb(a); return true;
    };
    cp->write_8bit = [base, seed_tlb](const address a, std::uint8_t *v) -> bool {
        if (a >= ARENA_MEM_SIZE) return false;
        base[a] = *v; seed_tlb(a); return true;
    };
    cp->write_16bit = [base, seed_tlb](const address a, std::uint16_t *v) -> bool {
        if (a + 2 > ARENA_MEM_SIZE) return false;
        std::memcpy(base + a, v, 2); seed_tlb(a); return true;
    };
    cp->write_32bit = [base, seed_tlb](const address a, std::uint32_t *v) -> bool {
        if (a + 4 > ARENA_MEM_SIZE) return false;
        std::memcpy(base + a, v, 4); seed_tlb(a); return true;
    };
    cp->write_64bit = [base, seed_tlb](const address a, std::uint64_t *v) -> bool {
        if (a + 8 > ARENA_MEM_SIZE) return false;
        std::memcpy(base + a, v, 8); seed_tlb(a); return true;
    };

    backend_env *ep = &e;
    cp->exception_handler = [ep](exception_type t, const std::uint32_t pc) -> bool {
        ep->exceptions++;
        ep->last_exception = t;
        ep->last_exception_pc = pc;
        return false;
    };
    cp->system_call_handler = [ep](const std::uint32_t) { ep->syscalls++; };
}

std::unique_ptr<backend_env> make_interpreter_env(bool ekalynx) {
    auto e = std::make_unique<backend_env>();
    e->name = ekalynx ? "ekalynx" : "dyncom";
    e->monitor = std::make_unique<r12l1::exclusive_monitor>(1);
    if (ekalynx)
        e->cpu = make_ekalynx_interpreter(e->monitor.get());
    else
        e->cpu = std::make_unique<dyncom_core>(e->monitor.get(), PAGE_BITS);
    wire_backend(*e);
    return e;
}

std::unique_ptr<backend_env> make_dynarmic_env() {
    auto e = std::make_unique<backend_env>();
    e->name = "dynarmic";
    // dynarmic_core reinterpret_casts the monitor to its own type, so the two
    // backends cannot share one.
    e->monitor = std::make_unique<dynarmic_exclusive_monitor>(1);
    e->cpu = std::make_unique<dynarmic_core>(e->monitor.get());
    wire_backend(*e);
    return e;
}

// A generated test program: an image, where it lives, how it starts.
struct program {
    std::vector<std::uint8_t> code;
    std::uint32_t addr = PROG_CODE_LO;
    bool thumb = false;
    std::uint32_t init[16] = {};
    std::uint32_t vfp_init[32] = {};
    std::uint32_t budget = 4096;
    const char *kind = "arm";
};

struct full_state {
    std::uint32_t reg[16];
    std::uint32_t cpsr;
    std::uint32_t vfp[32];
    std::uint32_t fpscr;
};

// IXC (bit 4) is excluded: the VFP host fast path documents that it does not
// raise the inexact cumulative flag.
constexpr std::uint32_t FPSCR_COMPARE_MASK = ~0x10u;

full_state capture(core &c) {
    full_state s{};
    for (int i = 0; i < 16; i++) s.reg[i] = c.get_reg(i);
    s.cpsr = c.get_cpsr();
    if (s.cpsr & 0x20) s.reg[15] &= ~1u;
    for (int i = 0; i < 32; i++) s.vfp[i] = c.get_vfp(i);
    s.fpscr = c.get_fpscr() & FPSCR_COMPARE_MASK;
    return s;
}

void seed_data_window(std::vector<std::uint8_t> &mem, std::uint32_t seed) {
    rng r(seed);
    for (std::uint32_t a = PROG_DATA_LO; a < PROG_DATA_HI; a += 4) {
        const std::uint32_t w = r.u32();
        std::memcpy(mem.data() + a, &w, 4);
    }
}

// Install a program image without touching the translation caches. `warm`
// keeps whatever the backend has cached, which is what makes block-cache and
// L1 behaviour observable at all.
void install(backend_env &e, const program &p) {
    std::memcpy(e.mem.data() + p.addr, p.code.data(), p.code.size());
}

full_state execute(backend_env &e, const program &p, bool single_step = false) {
    for (int i = 0; i < 15; i++) e.cpu->set_reg(i, p.init[i]);
    for (int i = 0; i < 32; i++) e.cpu->set_vfp(i, p.vfp_init[i]);
    e.cpu->set_fpscr(0);
    e.cpu->set_cpsr(p.thumb ? (0x10u | 0x20u) : 0x10u);
    e.cpu->set_pc(p.addr | (p.thumb ? 1u : 0u));
    if (single_step) {
        for (std::uint32_t i = 0; i < p.budget; ++i)
            e.cpu->step();
    } else {
        e.cpu->run(p.budget);
    }
    return capture(*e.cpu);
}

bool states_equal(const full_state &a, const full_state &b) {
    if (std::memcmp(a.reg, b.reg, sizeof(a.reg)) != 0) return false;
    if (a.cpsr != b.cpsr) return false;
    if (std::memcmp(a.vfp, b.vfp, sizeof(a.vfp)) != 0) return false;
    return a.fpscr == b.fpscr;
}

void dump_full(const char *tag, const full_state &s) {
    std::printf("  %-9s cpsr=%08X fpscr=%08X\n", tag, s.cpsr, s.fpscr);
    std::printf("           ");
    for (int i = 0; i < 16; i++) std::printf(" r%d=%08X", i, s.reg[i]);
    std::printf("\n");
}

// Re-run growing prefixes of a diverging program to find the first instruction
// whose result differs. Without this, a divergence is a wall of registers and a
// program the reader has to disassemble by hand.
void reduce_divergence(backend_env &dc, backend_env &da, const program &p, std::uint32_t seed) {
    const std::uint32_t step = p.thumb ? 2u : 4u;
    const std::uint32_t body = static_cast<std::uint32_t>(p.code.size()) - step;

    for (std::uint32_t n = step; n <= body; n += step) {
        program q = p;
        q.code.assign(p.code.begin(), p.code.begin() + n);
        if (p.thumb) push16(q.code, 0xE7FEu);
        else push32(q.code, 0xEAFFFFFEu);
        q.budget = n + 64;

        seed_data_window(dc.mem, seed);
        seed_data_window(da.mem, seed);
        install(dc, q);
        install(da, q);
        dc.cpu->clear_instruction_cache();
        da.cpu->clear_instruction_cache();
        dc.cpu->imb_range(q.addr, q.code.size());
        da.cpu->imb_range(q.addr, q.code.size());

        const full_state sd = execute(dc, q);
        const full_state sa = execute(da, q);
        const bool mem_ok = std::memcmp(dc.mem.data() + PROG_DATA_LO,
                                da.mem.data() + PROG_DATA_LO,
                                PROG_DATA_HI - PROG_DATA_LO)
            == 0;
        if (!states_equal(sd, sa) || !mem_ok) {
            std::uint32_t inst = 0;
            std::memcpy(&inst, p.code.data() + (n - step), step);
            std::printf("  first divergence at instruction %u: %0*X\n",
                (n / step) - 1, static_cast<int>(step * 2), inst);
            for (int i = 0; i < 16; i++) {
                if (sd.reg[i] != sa.reg[i])
                    std::printf("    r%-2d dyncom=%08X dynarmic=%08X\n", i, sd.reg[i], sa.reg[i]);
            }
            if (sd.cpsr != sa.cpsr)
                std::printf("    cpsr dyncom=%08X dynarmic=%08X\n", sd.cpsr, sa.cpsr);
            for (int i = 0; i < 32; i++) {
                if (sd.vfp[i] != sa.vfp[i])
                    std::printf("    s%-2d dyncom=%08X dynarmic=%08X\n", i, sd.vfp[i], sa.vfp[i]);
            }
            if (sd.fpscr != sa.fpscr)
                std::printf("    fpscr dyncom=%08X dynarmic=%08X\n", sd.fpscr, sa.fpscr);
            if (!mem_ok) std::printf("    (memory differs)\n");
            return;
        }
    }
    std::printf("  no single-instruction prefix reproduces it: the divergence needs "
                "the warm translation cache\n");
}

bool report_program_divergence(const char *suite, const program &p, std::uint32_t seed,
    const full_state &dc, const full_state &da,
    const std::vector<std::uint8_t> &mdc, const std::vector<std::uint8_t> &mda) {
    std::printf("[DIVERGENCE] %s (%s) seed=%u addr=%08X %s\n", suite, p.kind, seed,
        p.addr, p.thumb ? "thumb" : "arm");
    dump_full("dyncom", dc);
    dump_full("dynarmic", da);
    for (std::uint32_t a = PROG_DATA_LO; a < PROG_DATA_HI; a += 4) {
        std::uint32_t x, y;
        std::memcpy(&x, mdc.data() + a, 4);
        std::memcpy(&y, mda.data() + a, 4);
        if (x != y) {
            std::printf("  mem[%08X] dyncom=%08X dynarmic=%08X\n", a, x, y);
            break;
        }
    }
    std::printf("  code:");
    for (std::size_t i = 0; i < p.code.size(); i += (p.thumb ? 2 : 4)) {
        std::uint32_t w = 0;
        std::memcpy(&w, p.code.data() + i, p.thumb ? 2 : 4);
        std::printf(p.thumb ? " %04X" : " %08X", w);
    }
    std::printf("\n");
    return false;
}

// ---------------------------------------------------------------------------
// Program generators
// ---------------------------------------------------------------------------
// Only well-defined encodings are emitted. dyncom and dynarmic are both free to
// do whatever they like with UNPREDICTABLE forms, so generating them would
// produce divergences that mean nothing. The register assignment below is what
// keeps every generated access inside the mapped data window without having to
// simulate the program first.

// ARM: r9/r10 hold data pointers, r7 holds a small scaled-index value; none of
// the three is ever a destination, so the pointers stay in the window even with
// base write-back (bounded to +/-32 per access, well under the window margin).
constexpr int A_PTR1 = 9;
constexpr int A_PTR2 = 10;
constexpr int A_OFF = 7;
constexpr std::uint32_t A_WRITABLE[] = { 0, 1, 2, 3, 4, 5, 6, 8, 11, 12, 13, 14 };
constexpr std::uint32_t A_WRITABLE_N = sizeof(A_WRITABLE) / sizeof(A_WRITABLE[0]);

std::uint32_t a_wreg(rng &r) { return A_WRITABLE[r.range(A_WRITABLE_N)]; }
std::uint32_t a_anyreg(rng &r) {
    const std::uint32_t pick = r.range(A_WRITABLE_N + 3);
    if (pick < A_WRITABLE_N) return A_WRITABLE[pick];
    return (pick == A_WRITABLE_N) ? A_PTR1 : ((pick == A_WRITABLE_N + 1) ? A_PTR2 : A_OFF);
}
std::uint32_t a_cond(rng &r) { return (r.range(4) == 0) ? r.range(14) : 0xEu; }

std::uint32_t gen_arm_data_processing(rng &r) {
    std::uint32_t opcode = r.range(16);
    std::uint32_t s = r.flip() ? 1u : 0u;
    if (opcode >= 8 && opcode <= 11) s = 1; // TST/TEQ/CMP/CMN always set flags
    const std::uint32_t rd = (opcode >= 8 && opcode <= 11) ? 0u : a_wreg(r);
    // MOV and MVN ignore Rn and require the field to be zero; TST/TEQ/CMP/CMN
    // likewise require Rd to be zero (handled above). A non-zero SBZ field is
    // UNPREDICTABLE, and the backends legitimately differ there -- dynarmic
    // rejects it as undefined while dyncom executes it.
    const bool rn_sbz = (opcode == 13) || (opcode == 15);
    const std::uint32_t rn = rn_sbz ? 0u : a_anyreg(r);

    std::uint32_t i_bit = 0, operand2 = 0;
    switch (r.range(3)) {
    case 0: // #imm rotated
        i_bit = 1;
        operand2 = (r.range(16) << 8) | r.range(256);
        break;
    case 1: // Rm shifted by an immediate
        operand2 = (r.range(32) << 7) | (r.range(4) << 5) | a_anyreg(r);
        break;
    default: // Rm shifted by Rs
        operand2 = (a_anyreg(r) << 8) | (r.range(4) << 5) | (1u << 4) | a_anyreg(r);
        break;
    }
    return (a_cond(r) << 28) | (i_bit << 25) | (opcode << 21) | (s << 20) | (rn << 16)
        | (rd << 12) | operand2;
}

std::uint32_t gen_arm_multiply(rng &r) {
    const std::uint32_t rd = a_wreg(r);
    std::uint32_t rm = a_anyreg(r);
    if (rm == rd) rm = (rd == A_PTR1) ? A_PTR2 : A_PTR1; // Rd == Rm is UNPREDICTABLE
    const std::uint32_t rs = a_anyreg(r);
    const std::uint32_t s = r.flip() ? 1u : 0u;
    if (r.flip()) { // MLA
        const std::uint32_t rn = a_anyreg(r);
        return (a_cond(r) << 28) | (1u << 21) | (s << 20) | (rd << 16) | (rn << 12)
            | (rs << 8) | (9u << 4) | rm;
    }
    return (a_cond(r) << 28) | (s << 20) | (rd << 16) | (rs << 8) | (9u << 4) | rm;
}

std::uint32_t gen_arm_single_transfer(rng &r) {
    const std::uint32_t p = r.flip() ? 1u : 0u;
    const std::uint32_t u = r.flip() ? 1u : 0u;
    const std::uint32_t b = r.flip() ? 1u : 0u;
    const std::uint32_t l = r.flip() ? 1u : 0u;
    // P == 0 already writes back; W == 1 there would mean the unprivileged
    // LDRT/STRT forms, which is a different instruction.
    const std::uint32_t w = p ? (r.flip() ? 1u : 0u) : 0u;
    const std::uint32_t rn = r.flip() ? A_PTR1 : A_PTR2;
    const std::uint32_t rt = a_wreg(r);

    std::uint32_t i_bit = 0, offset = 0;
    if (r.flip()) {
        // Immediate: the magnitude is small enough that write-back cannot walk
        // the pointer out of the window. Any form that writes the base back
        // keeps the offset word-aligned, otherwise a later word access would
        // become unaligned -- where the backends legally differ (rotate the
        // loaded word vs perform a true unaligned access).
        const bool writes_base = (w != 0) || (p == 0);
        offset = (b && !writes_base) ? r.range(33) : (r.range(9) * 4);
    } else {
        // Scaled register: the index register holds a small value.
        i_bit = 1;
        offset = (r.range(3) << 7) | (0u << 5) | A_OFF; // LSL #0..2
    }
    return (a_cond(r) << 28) | (1u << 26) | (i_bit << 25) | (p << 24) | (u << 23)
        | (b << 22) | (w << 21) | (l << 20) | (rn << 16) | (rt << 12) | offset;
}

std::uint32_t gen_arm_halfword(rng &r) {
    const std::uint32_t p = r.flip() ? 1u : 0u;
    const std::uint32_t u = r.flip() ? 1u : 0u;
    const std::uint32_t w = p ? (r.flip() ? 1u : 0u) : 0u;
    const std::uint32_t rn = r.flip() ? A_PTR1 : A_PTR2;
    const std::uint32_t rt = a_wreg(r);

    std::uint32_t l, sbit, h;
    if (r.flip()) { // STRH
        l = 0; sbit = 0; h = 1;
    } else {
        l = 1;
        switch (r.range(3)) {
        case 0: sbit = 0; h = 1; break;  // LDRH
        case 1: sbit = 1; h = 0; break;  // LDRSB
        default: sbit = 1; h = 1; break; // LDRSH
        }
    }

    std::uint32_t i_bit, offset_field;
    if (r.flip()) {
        i_bit = 1;
        const bool writes_base = (w != 0) || (p == 0);
        const std::uint32_t off = writes_base ? (r.range(9) * 4) : (r.range(17) * 2);
        offset_field = ((off & 0xF0u) << 4) | (off & 0x0Fu);
    } else {
        i_bit = 0;
        offset_field = A_OFF;
    }
    return (a_cond(r) << 28) | (p << 24) | (u << 23) | (i_bit << 22) | (w << 21)
        | (l << 20) | (rn << 16) | (rt << 12) | offset_field | (1u << 7)
        | (sbit << 6) | (h << 5) | (1u << 4);
}

std::uint32_t gen_arm_block_transfer(rng &r, bool straddle_page) {
    const std::uint32_t p = r.flip() ? 1u : 0u;
    const std::uint32_t u = r.flip() ? 1u : 0u;
    const std::uint32_t w = r.flip() ? 1u : 0u;
    const std::uint32_t l = r.flip() ? 1u : 0u;
    const std::uint32_t rn = straddle_page ? A_PTR1 : A_PTR2;

    std::uint32_t list = 0;
    while (list == 0) {
        for (std::uint32_t i = 0; i < A_WRITABLE_N; i++) {
            if (r.flip()) list |= 1u << A_WRITABLE[i];
        }
    }
    return (a_cond(r) << 28) | (4u << 25) | (p << 24) | (u << 23) | (w << 21)
        | (l << 20) | (rn << 16) | list;
}

// PC-relative literal loads, and STMDB without write-back whose list includes
// PC (APCS frame setup). Neither can move a pointer register.
std::uint32_t gen_arm_pc_relative(rng &r) {
    if (r.flip()) {
        const std::uint32_t u = r.flip() ? 1u : 0u;
        const std::uint32_t b = r.flip() ? 1u : 0u;
        return (a_cond(r) << 28) | 0x051F0000u | (u << 23) | (b << 22) | (a_wreg(r) << 12)
            | (r.range(16) * 4);
    }
    std::uint32_t list = 1u << 15;
    for (std::uint32_t i = 0; i < A_WRITABLE_N; i++) {
        if (r.flip()) list |= 1u << A_WRITABLE[i];
    }
    return (a_cond(r) << 28) | 0x09000000u | (A_PTR2 << 16) | list;
}

// Thumb: r5 is the data pointer and r6 a small index; neither is ever written,
// and the low-register forms have no write-back, so no drift is possible.
constexpr int T_PTR = 5;
constexpr int T_OFF = 6;
constexpr std::uint32_t T_WRITABLE[] = { 0, 1, 2, 3, 4, 7 };
constexpr std::uint32_t T_WRITABLE_N = sizeof(T_WRITABLE) / sizeof(T_WRITABLE[0]);

std::uint32_t t_wreg(rng &r) { return T_WRITABLE[r.range(T_WRITABLE_N)]; }
std::uint32_t t_anyreg(rng &r) {
    const std::uint32_t pick = r.range(T_WRITABLE_N + 2);
    if (pick < T_WRITABLE_N) return T_WRITABLE[pick];
    return (pick == T_WRITABLE_N) ? T_PTR : T_OFF;
}

std::uint16_t gen_thumb_inst(rng &r) {
    switch (r.range(8)) {
    case 0: { // LSL/LSR/ASR by immediate
        const std::uint32_t op = r.range(3);
        return static_cast<std::uint16_t>((op << 11) | (r.range(32) << 6)
            | (t_anyreg(r) << 3) | t_wreg(r));
    }
    case 1: { // ADD/SUB register or 3-bit immediate
        const std::uint32_t i_bit = r.flip() ? 1u : 0u;
        const std::uint32_t op = r.flip() ? 1u : 0u;
        const std::uint32_t rn = i_bit ? r.range(8) : t_anyreg(r);
        return static_cast<std::uint16_t>(0x1800u | (i_bit << 10) | (op << 9)
            | (rn << 6) | (t_anyreg(r) << 3) | t_wreg(r));
    }
    case 2: { // MOV/CMP/ADD/SUB 8-bit immediate
        const std::uint32_t op = r.range(4);
        const std::uint32_t rd = (op == 1) ? t_anyreg(r) : t_wreg(r); // CMP writes nothing
        return static_cast<std::uint16_t>(0x2000u | (op << 11) | (rd << 8) | r.range(256));
    }
    case 3: { // ALU operations
        const std::uint32_t op = r.range(16);
        const std::uint32_t rd = (op == 8 || op == 10 || op == 11) // TST/CMP/CMN
            ? t_anyreg(r) : t_wreg(r);
        return static_cast<std::uint16_t>(0x4000u | (op << 6) | (t_anyreg(r) << 3) | rd);
    }
    case 4: { // High-register ADD/CMP/MOV; never touches SP or PC
        const std::uint32_t op = r.range(3);
        const std::uint32_t rd = 8 + r.range(5);  // r8..r12
        const std::uint32_t rm = t_anyreg(r);
        return static_cast<std::uint16_t>(0x4400u | (op << 8) | (1u << 7)
            | (rm << 3) | (rd & 7));
    }
    case 5: { // Register-offset load/store
        const std::uint32_t op = r.range(8);
        return static_cast<std::uint16_t>(0x5000u | (op << 9) | (T_OFF << 6)
            | (T_PTR << 3) | t_wreg(r));
    }
    case 6: { // Word / byte immediate-offset load/store
        const std::uint32_t b = r.flip() ? 1u : 0u;
        const std::uint32_t l = r.flip() ? 1u : 0u;
        const std::uint32_t off = b ? r.range(32) : r.range(24);
        return static_cast<std::uint16_t>(0x6000u | (b << 12) | (l << 11)
            | (off << 6) | (T_PTR << 3) | t_wreg(r));
    }
    default: { // Halfword immediate-offset load/store
        const std::uint32_t l = r.flip() ? 1u : 0u;
        return static_cast<std::uint16_t>(0x8000u | (l << 11) | (r.range(24) << 6)
            | (T_PTR << 3) | t_wreg(r));
    }
    }
}

void set_common_init(program &p, rng &r) {
    for (int i = 0; i < 15; i++) p.init[i] = r.u32();
    if (p.thumb) {
        p.init[T_PTR] = PROG_DATA_PTR;
        p.init[T_OFF] = r.range(16) * 4;
    } else {
        p.init[A_PTR1] = PROG_DATA_PTR;
        p.init[A_PTR2] = PROG_DATA_PTR + 0x400;
        p.init[A_OFF] = r.range(16) * 4;
    }
}

program gen_arm_program(rng &r, std::uint32_t addr, std::uint32_t length) {
    program p;
    p.addr = addr;
    p.thumb = false;
    p.kind = "arm-mixed";
    set_common_init(p, r);

    // Triage aid: restrict generation to one instruction class so a divergence
    // can be attributed without hand-decoding a whole program.
    static const char *only = std::getenv("EKA2L1_DIFFTEST_ARM_ONLY");

    for (std::uint32_t i = 0; i < length; i++) {
        std::uint32_t inst;
        if (only) {
            if (std::strcmp(only, "dp") == 0) inst = gen_arm_data_processing(r);
            else if (std::strcmp(only, "ls") == 0) inst = gen_arm_single_transfer(r);
            else if (std::strcmp(only, "hw") == 0) inst = gen_arm_halfword(r);
            else if (std::strcmp(only, "blk") == 0) inst = gen_arm_block_transfer(r, r.flip());
            else if (std::strcmp(only, "pc") == 0) inst = gen_arm_pc_relative(r);
            else inst = gen_arm_multiply(r);
            push32(p.code, inst);
            continue;
        }
        switch (r.range(11)) {
        case 0: case 1: case 2: case 3:
            inst = gen_arm_data_processing(r);
            break;
        case 4: case 5:
            inst = gen_arm_single_transfer(r);
            break;
        case 6:
            inst = gen_arm_halfword(r);
            break;
        case 7: case 8:
            // Half of the block transfers use the pointer sitting on the page
            // edge, so the LDM/STM page cursor has to re-resolve mid-run.
            inst = gen_arm_block_transfer(r, r.flip());
            break;
        case 10:
            inst = gen_arm_pc_relative(r);
            break;
        default:
            inst = gen_arm_multiply(r);
            break;
        }
        push32(p.code, inst);
    }
    push32(p.code, 0xEAFFFFFEu); // b .
    p.budget = length * 4 + 64;
    return p;
}

program gen_thumb_program(rng &r, std::uint32_t addr, std::uint32_t length) {
    program p;
    p.addr = addr;
    p.thumb = true;
    p.kind = "thumb-mixed";
    set_common_init(p, r);

    for (std::uint32_t i = 0; i < length; i++) {
        push16(p.code, gen_thumb_inst(r));
    }
    push16(p.code, 0xE7FEu); // b .
    p.budget = length * 4 + 64;
    return p;
}

// ---------------------------------------------------------------------------
// Differential suites
// ---------------------------------------------------------------------------

struct coverage {
    std::uint64_t programs = 0;
    std::uint64_t fallback_insts = 0;
    std::uint64_t accel_attaches = 0;
    std::uint64_t accel_bulk_iterations = 0;
};

// Run one program on both backends and compare everything guest-visible.
// `reset_caches` is what separates a cold case from an arena case: leaving the
// caches warm is the only way block reuse, the L1 and the ASID tag can be
// observed at all.
bool run_pair(const char *suite, backend_env &dc, backend_env &da, const program &p,
    std::uint32_t seed, bool reset_caches, coverage &cov, bool step_oracle = false) {
    seed_data_window(dc.mem, seed);
    seed_data_window(da.mem, seed);
    install(dc, p);
    install(da, p);

    if (reset_caches) {
        dc.cpu->clear_instruction_cache();
        da.cpu->clear_instruction_cache();
        dc.cpu->imb_range(p.addr, p.code.size());
        da.cpu->imb_range(p.addr, p.code.size());
    }

    dynarmic_reset_interpreter_fallback_for_test();
    dyncom_reset_loop_accel_counters_for_test();
    dc.exceptions = 0;
    da.exceptions = 0;

    const full_state sd = execute(dc, p);
    cov.accel_attaches += dyncom_loop_accel_attaches_for_test();
    cov.accel_bulk_iterations += dyncom_loop_accel_bulk_iterations_for_test();

    dynarmic_reset_interpreter_fallback_for_test();
    const full_state sa = execute(da, p, step_oracle);
    const std::uint64_t fallback = dynarmic_interpreter_fallback_for_test();
    cov.fallback_insts += fallback;
    cov.programs++;

    if (dc.exceptions != 0 || da.exceptions != 0) {
        // Programs are generated to be well-defined and fault-free. An exception
        // means the generator emitted an encoding it should not have -- comparing
        // the two backends past that point is meaningless, since they are free to
        // handle UNDEFINED/UNPREDICTABLE forms differently.
        std::printf("[HARNESS BUG] %s: guest exception (dyncom=%llu type=%d pc=%08X, "
                    "dynarmic=%llu type=%d pc=%08X) addr=%08X seed=%u\n",
            suite, static_cast<unsigned long long>(dc.exceptions),
            static_cast<int>(dc.last_exception), dc.last_exception_pc,
            static_cast<unsigned long long>(da.exceptions),
            static_cast<int>(da.last_exception), da.last_exception_pc, p.addr, seed);
        return false;
    }

    if (fallback != 0) {
        // dynarmic executed part of this program with its own embedded dyncom,
        // so agreement here would be dyncom-vs-dyncom. Report rather than pass.
        std::printf("[HARNESS BUG] %s: dynarmic fell back to its interpreter for "
                    "%llu instruction(s) at addr=%08X seed=%u -- the oracle is not "
                    "independent for this case\n",
            suite, static_cast<unsigned long long>(fallback), p.addr, seed);
        return false;
    }

    const bool mem_ok = std::memcmp(dc.mem.data() + PROG_DATA_LO,
                            da.mem.data() + PROG_DATA_LO, PROG_DATA_HI - PROG_DATA_LO)
        == 0;
    if (!states_equal(sd, sa) || !mem_ok) {
        report_program_divergence(suite, p, seed, sd, sa, dc.mem, da.mem);
        reduce_divergence(dc, da, p, seed);
        return false;
    }
    return true;
}

// Cold cases: every program gets a flushed translation cache, so this isolates
// instruction semantics -- the ALU, shifter, addressing modes, the inline
// memory accessors, the LDM/STM cursor and the Thumb paths.
std::uint32_t suite_cold(backend_env &dc, backend_env &da, std::uint32_t base_seed,
    std::uint32_t count, coverage &cov) {
    std::uint32_t failures = 0;
    for (std::uint32_t i = 0; i < count && failures < 10; i++) {
        const std::uint32_t seed = base_seed + i;
        rng r(seed);
        const bool thumb = r.flip();
        const std::uint32_t len = 4 + r.range(20);
        // Some ARM programs straddle a code page so execution continues onto the next page.
        rng placement(seed ^ 0x27D4EB2Fu);
        const std::uint32_t addr = !thumb && placement.flip()
            ? PROG_CODE_LO + 0x1000 - 4 * placement.range(len + 1) : PROG_CODE_LO;
        const program p = thumb ? gen_thumb_program(r, PROG_CODE_LO, len)
                                : gen_arm_program(r, addr, len);
        if (!run_pair("cold", dc, da, p, seed, true, cov)) failures++;
    }
    return failures;
}

// Arena: many programs resident at once, laid out so their entry blocks all
// collide in the same direct-mapped L1 slot, executed in shuffled order with
// the caches left warm. This is what makes a block-cache or L1 tagging bug
// observable; a cold, single-address harness cannot see one.
std::uint32_t suite_arena(backend_env &dc, backend_env &da, std::uint32_t base_seed,
    std::uint32_t rounds, coverage &cov) {
    constexpr std::uint32_t PROGRAMS = 24;
    std::vector<program> progs;
    progs.reserve(PROGRAMS);

    for (std::uint32_t i = 0; i < PROGRAMS; i++) {
        rng r(base_seed ^ (0x1000193u * (i + 1)));
        const std::uint32_t addr = PROG_CODE_LO + i * PROG_CODE_STRIDE;
        const bool thumb = (i & 1) != 0;
        program p = thumb ? gen_thumb_program(r, addr, 6 + r.range(10))
                          : gen_arm_program(r, addr, 6 + r.range(10));
        p.kind = thumb ? "arena-thumb" : "arena-arm";
        progs.push_back(std::move(p));
    }

    // Install everything and invalidate once; from here the caches stay warm.
    for (const program &p : progs) {
        install(dc, p);
        install(da, p);
    }
    dc.cpu->clear_instruction_cache();
    da.cpu->clear_instruction_cache();

    std::uint32_t failures = 0;
    for (std::uint32_t round = 0; round < rounds && failures < 10; round++) {
        rng order(base_seed + 0x51ED2701u + round);
        for (std::uint32_t n = 0; n < PROGRAMS; n++) {
            const program &p = progs[order.range(PROGRAMS)];
            if (!run_pair("arena", dc, da, p, base_seed + round, false, cov)) {
                failures++;
                break;
            }
        }
    }
    return failures;
}

// ASID: the same virtual address backed by different code in two address
// spaces. dyncom is told about the switch through set_asid and must keep the
// two translations apart without flushing; dynarmic has no ASID concept, so it
// is flushed on every switch and is therefore the ground truth.
std::uint32_t suite_asid(backend_env &dc, backend_env &da, std::uint32_t base_seed,
    std::uint32_t rounds, coverage &cov) {
    constexpr std::uint32_t VA = PROG_CODE_LO + 0x4000;

    program space[2];
    for (int i = 0; i < 2; i++) {
        rng r(base_seed ^ (0xB5297A4Du * static_cast<std::uint32_t>(i + 1)));
        space[i] = gen_arm_program(r, VA, 8 + r.range(8));
        space[i].kind = (i == 0) ? "asid-space-0" : "asid-space-1";
        // Both spaces start from the same registers so a divergence can only
        // come from executing the wrong image.
        rng shared(base_seed);
        set_common_init(space[i], shared);
    }

    dc.cpu->clear_instruction_cache();
    da.cpu->clear_instruction_cache();

    std::uint32_t failures = 0;
    for (std::uint32_t round = 0; round < rounds && failures < 10; round++) {
        const int which = static_cast<int>(round & 1);
        const std::uint32_t asid = 1u + static_cast<std::uint32_t>(which);

        // Swap in this space's image WITHOUT invalidating dyncom's cache: a
        // correctly ASID-tagged cache keeps one translation per space and must
        // pick the right one. dynarmic is flushed so it always re-translates.
        dc.cpu->set_asid(asid);
        da.cpu->clear_instruction_cache();

        if (!run_pair("asid", dc, da, space[which], base_seed + round, false, cov)) {
            failures++;
        }
    }
    dc.cpu->set_asid(0);
    return failures;
}

// Loop accelerator: the canonical shapes its translation-time matcher accepts.
// Run to completion so the bulk step actually executes, and assert afterwards
// that it attached at all -- a matcher that silently stopped matching would
// otherwise look like a clean pass.
std::uint32_t suite_loops(backend_env &dc, backend_env &da, std::uint32_t base_seed,
    std::uint32_t count, coverage &cov) {
    std::uint32_t failures = 0;

    for (std::uint32_t i = 0; i < count && failures < 10; i++) {
        const std::uint32_t seed = base_seed + i;
        rng r(seed);

        program p;
        p.addr = PROG_CODE_LO;
        p.thumb = true;
        set_common_init(p, r);

        const std::uint32_t iterations = 3 + r.range(120);
        p.init[1] = PROG_DATA_PTR - 0x800;             // source
        p.init[2] = PROG_DATA_PTR - 0x800 + 0x800;     // destination
        p.init[3] = iterations;
        p.init[T_PTR] = PROG_DATA_PTR;
        p.init[T_OFF] = 0;

        const std::uint32_t shape = r.range(4);
        switch (shape) {
        case 0: // word copy
            p.kind = "loop-word-copy";
            push16(p.code, 0x6808); // ldr  r0, [r1]
            push16(p.code, 0x6010); // str  r0, [r2]
            push16(p.code, 0x3104); // adds r1, #4
            push16(p.code, 0x3204); // adds r2, #4
            break;
        case 1: // halfword copy
            p.kind = "loop-halfword-copy";
            push16(p.code, 0x8808); // ldrh r0, [r1]
            push16(p.code, 0x8010); // strh r0, [r2]
            push16(p.code, 0x3102); // adds r1, #2
            push16(p.code, 0x3202); // adds r2, #2
            break;
        case 2: // byte copy
            p.kind = "loop-byte-copy";
            push16(p.code, 0x7808); // ldrb r0, [r1]
            push16(p.code, 0x7010); // strb r0, [r2]
            push16(p.code, 0x3101); // adds r1, #1
            push16(p.code, 0x3201); // adds r2, #1
            break;
        default: // shift/mask convert: 32bpp -> 16bpp style
            p.kind = "loop-convert";
            push16(p.code, 0x6808); // ldr  r0, [r1]
            push16(p.code, 0x0A00); // lsrs r0, r0, #8
            push16(p.code, 0x8010); // strh r0, [r2]
            push16(p.code, 0x3104); // adds r1, #4
            push16(p.code, 0x3202); // adds r2, #2
            break;
        }
        push16(p.code, 0x3B01); // subs r3, #1
        // Branch back to the top of the body.
        // Thumb B<cond> is relative to (branch address + 4), i.e. two halfwords
        // past the branch itself.
        const std::uint32_t body_halfwords = static_cast<std::uint32_t>(p.code.size() / 2);
        const std::int32_t back = -static_cast<std::int32_t>(body_halfwords + 2);
        push16(p.code, static_cast<std::uint16_t>(0xD100u | (back & 0xFF))); // bne body
        push16(p.code, 0xE7FE); // b .

        p.budget = iterations * 16 + 256;
        if (!run_pair("loops", dc, da, p, seed, true, cov)) failures++;
    }
    return failures;
}

std::uint32_t check_thumb_counted_word_loop(backend_env &dc, backend_env &da, coverage &cov) {
    program p;
    p.thumb = true;
    p.kind = "loop-two-word-mix";
    // Load two pixels, mix them using a stack coefficient and a literal mask,
    // spill a scratch word and advance by STM writeback before the signed CMP.
    for (const std::uint16_t hw : {
             0x6808, 0x6814, 0x9d00, 0x4e08, 0x46ae, 0x1b00, 0x4368, 0x0a00,
             0x1900, 0x4030, 0x4676, 0x4330, 0x9601, 0xc201, 0x3104, 0x3301,
             0x4563, 0xdbed, 0xe7fe, 0x46c0 }) {
        push16(p.code, hw);
    }
    push32(p.code, 0x00ff00ff);
    p.init[1] = PROG_DATA_PTR - 128;
    p.init[2] = PROG_DATA_PTR + 512;
    p.init[3] = static_cast<std::uint32_t>(-19);
    p.init[12] = 64;
    p.init[13] = PROG_DATA_PTR + 1024;

    std::uint32_t failures = 0;
    for (const auto source : { PROG_DATA_PTR - 128, p.init[2] - 4, p.init[13] }) {
        p.init[1] = source;
        for (const std::uint32_t budget : { 35, 72, 4096 }) {
            p.budget = budget;
            const auto iterations_before = cov.accel_bulk_iterations;
            if (!run_pair("counted-word-loop", dc, da, p, 0xc0123, true, cov, budget != 4096)) {
                ++failures;
            } else if (std::string_view(dc.name) == "dyncom" && (cov.accel_bulk_iterations > iterations_before) != (budget != 35)) {
                std::printf("[HARNESS BUG] unexpected counted word loop batching\n");
                ++failures;
            }
        }
    }
    return failures;
}

// Regression test for the VMLA/VMLS product-rounding fix: s8 = s9 * s10
// followed by s8 -= s9 * s10 must be exactly zero, because a chained (non-fused)
// multiply-accumulate rounds the product to the destination precision before
// accumulating it. dyncom used to carry the multiply's extra significand bits
// into the add and leave a sub-ulp residue.
std::uint32_t check_vfp_mac_cancellation(backend_env &dc, backend_env &da) {
    program p;
    p.addr = PROG_CODE_LO;
    p.kind = "vfp-mac-cancellation";
    p.vfp_init[9] = 0x3F800001u;  // 1.0000001f
    p.vfp_init[10] = 0x40533333u; // 3.3f
    push32(p.code, 0xEE244A85u);  // vmul.f32 s8, s9, s10
    push32(p.code, 0xEE044AC5u);  // vmls.f32 s8, s9, s10
    push32(p.code, 0xEAFFFFFEu);
    p.budget = 64;

    install(dc, p);
    install(da, p);
    dc.cpu->clear_instruction_cache();
    da.cpu->clear_instruction_cache();
    dc.cpu->imb_range(p.addr, p.code.size());
    da.cpu->imb_range(p.addr, p.code.size());

    const full_state sd = execute(dc, p);
    const full_state sa = execute(da, p);
    if (sd.vfp[8] == sa.vfp[8] && sd.vfp[8] == 0) {
        return 0;
    }
    std::printf("[DIVERGENCE] vfp-mac-cancellation: vmls after vmul leaves dyncom "
                "s8=%08X, dynarmic s8=%08X; expected exactly zero (the product must "
                "be rounded to single before it is accumulated)\n",
        sd.vfp[8], sa.vfp[8]);
    return 1;
}

// ---------------------------------------------------------------------------
// Instructions dyncom cannot execute must become guest exceptions
// ---------------------------------------------------------------------------
// A guest that jumps into data executes whatever the bytes decode to. Three of
// those paths used to end somewhere other than a guest exception:
//
//  * GetAddressingOp() covers fewer encodings than the ldr/str and misc
//    load/store decode patterns accept, and returns null for the rest. The
//    handlers called through that pointer -- host death at pc = 0, with the
//    guest instruction still sitting in an argument register.
//  * decode_arm_instruction() failure left `idx` uninitialised and the
//    translator indexed arm_instruction_trans[] with it.
//  * Thumb BKPT was translated to 0xEF000000, which is SVC. A guest breakpoint
//    entered the system-call handler and never raised a breakpoint exception.
//
// dynarmic is not an oracle here: what a backend does with an UNPREDICTABLE or
// unallocated encoding is its own business. The assertion is only that dyncom
// reports it to the guest instead of acting on it.

struct undef_case {
    const char *name;
    std::uint32_t inst; // ARM encoding, or Thumb halfword when `thumb`
    bool thumb;
    bool cond_hi;       // prefix with a compare that makes cond = HI pass
    exception_type want;
    const char *why;
};

std::uint32_t check_undefined_instructions(backend_env &dc) {
    // The ARM cases are unconditional so that no flag setup is needed, except
    // the first: that one is the exact instruction from the crash report, and
    // it carries cond = HI.
    static const undef_case cases[] = {
        { "mls-null-addr-field", 0x80A3EEF8u, false, true, exception_type_undefined_inst,
            "post-indexed STRD with write-back (BITS(21,22) == 1), the encoding that "
            "killed the host in the field" },
        { "mls-null-addr", 0xE02000B0u, false, false, exception_type_undefined_inst,
            "post-indexed STRH with write-back" },
        { "ls-null-addr", 0xE6000010u, false, false, exception_type_undefined_inst,
            "media-space encoding the STR decode pattern accepts because it does not "
            "exclude bit 4" },
        { "undecodable", 0xE0500090u, false, false, exception_type_undefined_inst,
            "unallocated encoding in the multiply space" },
        { "thumb-bkpt", 0x0000BEABu, true, false, exception_type_breakpoint,
            "Thumb BKPT #0xAB" },
    };

    std::uint32_t failures = 0;
    for (const undef_case &c : cases) {
        program p;
        p.addr = PROG_CODE_LO;
        p.thumb = c.thumb;
        p.kind = c.name;
        p.budget = 64;

        if (c.cond_hi) {
            p.init[0] = 1;
            p.init[1] = 2;
            push32(p.code, 0xE1510000u); // cmp r1, r0 -> C set, Z clear, so HI passes
        }
        if (c.thumb) {
            push16(p.code, static_cast<std::uint16_t>(c.inst));
            push16(p.code, 0xE7FEu); // b .
        } else {
            push32(p.code, c.inst);
            push32(p.code, 0xEAFFFFFEu); // b .
        }

        install(dc, p);
        dc.cpu->clear_instruction_cache();
        dc.cpu->imb_range(p.addr, p.code.size());
        dc.exceptions = 0;
        dc.syscalls = 0;
        dc.last_exception = exception_type_unk;

        // Reaching the next line at all is half the assertion: unfixed, three
        // of these cases branch through a null or garbage function pointer.
        execute(dc, p);

        if (dc.exceptions == 1 && dc.last_exception == c.want && dc.syscalls == 0) {
            continue;
        }
        std::printf("[DIVERGENCE] %s: %s should raise exception %d, got %llu exception(s) "
                    "(last = %d) and %llu system call(s)\n",
            c.name, c.why, static_cast<int>(c.want),
            static_cast<unsigned long long>(dc.exceptions),
            static_cast<int>(dc.last_exception),
            static_cast<unsigned long long>(dc.syscalls));
        failures++;
    }
    return failures;
}

// A scripting hook or debugger does not just observe a breakpoint: it restores
// the instruction the BKPT displaced and asks the core to stop so the caller can
// single-step it. dyncom has to hand control back in a state where that step is
// possible -- PC still on the breakpoint, and still in the instruction set the
// guest was running. Getting either wrong is silent: the guest resumes and dies
// somewhere else entirely.
std::uint32_t check_breakpoint_resume(backend_env &dc) {
    // Thumb, because that is the case where the instruction set can be lost:
    // BKPT is two bytes and an ARM-mode resume would read the next halfword as
    // part of a 4-byte instruction.
    static constexpr std::uint16_t DISPLACED = 0x2001u; // movs r0, #1
    static constexpr std::uint16_t THUMB_BKPT = 0xBE00u;

    static_assert(PROG_CODE_LO == 0x10000u,
        "the BX target above is built from this literal");

    program p;
    p.addr = PROG_CODE_LO;
    p.thumb = false;
    p.kind = "bkpt-resume";
    p.budget = 64;

    // Enter Thumb with a BX at run time rather than starting there. That is what
    // leaves CPSR.T stale behind the live TFlag, which is the state the handler
    // has to be handed back in one piece.
    const std::uint32_t bkpt_addr = PROG_CODE_LO + 0x10;

    push32(p.code, 0xE3A02801u);          // mov r2, #0x10000
    push32(p.code, 0xE2822011u);          // add r2, r2, #0x11   (bkpt_addr | 1)
    push32(p.code, 0xE12FFF12u);          // bx  r2
    push32(p.code, 0xE1A00000u);          // nop (pad to bkpt_addr)
    push16(p.code, THUMB_BKPT);
    push16(p.code, 0x2102u);              // movs r1, #2
    push16(p.code, 0xE7FEu);              // b .

    install(dc, p);
    core *cpu = dc.cpu.get();
    std::uint8_t *mem = dc.mem.data();
    bool handled = false;

    auto previous_handler = cpu->exception_handler;
    cpu->exception_handler = [cpu, mem, bkpt_addr, &handled](exception_type t,
                                 const std::uint32_t) -> bool {
        if (t != exception_type_breakpoint) {
            return false;
        }

        // What manager::scripts::handle_breakpoint does: stop the core, put the
        // displaced instruction back, and rewind PC onto it.
        handled = true;
        cpu->stop();
        std::memcpy(mem + bkpt_addr, &DISPLACED, sizeof(DISPLACED));
        cpu->imb_range(bkpt_addr, sizeof(DISPLACED));
        cpu->set_pc(bkpt_addr);
        return true;
    };

    cpu->clear_instruction_cache();
    cpu->imb_range(p.addr, p.code.size());
    dc.exceptions = 0;
    dc.syscalls = 0;

    execute(dc, p);

    const std::uint32_t pc_after = cpu->get_pc();
    const std::uint32_t cpsr_after = cpu->get_cpsr();

    std::uint32_t failures = 0;

    if (!handled) {
        std::printf("[DIVERGENCE] bkpt-resume: the Thumb BKPT never reached the handler\n");
        return 1;
    }

    if (pc_after != bkpt_addr) {
        std::printf("[DIVERGENCE] bkpt-resume: PC moved to %08X, expected to stay on the "
                    "breakpoint at %08X -- the displaced instruction would be skipped\n",
            pc_after, bkpt_addr);
        failures++;
    }

    if ((cpsr_after & 0x20u) == 0) {
        std::printf("[DIVERGENCE] bkpt-resume: CPSR.T cleared (cpsr=%08X) -- the guest would "
                    "resume in ARM mode on Thumb code\n",
            cpsr_after);
        failures++;
    }

    // The step the hook stopped for. It must execute the restored instruction,
    // in Thumb, and land on the next halfword.
    cpu->set_pc(bkpt_addr);
    cpu->run(1);

    if (cpu->get_reg(0) != 1) {
        std::printf("[DIVERGENCE] bkpt-resume: single step left r0=%08X, expected 1 -- the "
                    "restored instruction did not execute\n",
            cpu->get_reg(0));
        failures++;
    }

    if (cpu->get_pc() != bkpt_addr + sizeof(DISPLACED)) {
        std::printf("[DIVERGENCE] bkpt-resume: single step ended at %08X, expected %08X\n",
            cpu->get_pc(), static_cast<std::uint32_t>(bkpt_addr + sizeof(DISPLACED)));
        failures++;
    }

    cpu->exception_handler = previous_handler;
    return failures;
}

// Block links must not survive an IMB issued from an SVC. The SVC does not end
// its block, so the branch after it still reads that block's link slot after
// the flush and has to re-resolve its target instead of running the stale
// translation.
std::uint32_t check_block_link_invalidation(backend_env &dc) {
    static constexpr std::uint32_t ADD_ONE = 0xE2800001u;     // add r0, r0, #1
    static constexpr std::uint32_t ADD_SIXTEEN = 0xE2800010u; // add r0, r0, #16

    program p;
    p.addr = PROG_CODE_LO;
    p.thumb = false;
    p.kind = "block-link-imb";
    p.budget = 1000;

    const std::uint32_t target = PROG_CODE_LO + 12;

    push32(p.code, 0xEF000000u); // svc #0
    push32(p.code, 0xEA000000u); // b target
    push32(p.code, 0xE1A00000u); // nop
    push32(p.code, ADD_ONE);     // target
    push32(p.code, 0xEAFFFFFAu); // b PROG_CODE_LO

    install(dc, p);
    core *cpu = dc.cpu.get();
    std::uint8_t *mem = dc.mem.data();
    std::uint32_t calls = 0;

    // The first two passes link the branch; the third rewrites the target; the
    // sixth stops before its add.
    auto previous_handler = cpu->system_call_handler;
    cpu->system_call_handler = [cpu, mem, target, &calls](const std::uint32_t) {
        calls++;
        if (calls == 3) {
            std::memcpy(mem + target, &ADD_SIXTEEN, sizeof(ADD_SIXTEEN));
            cpu->imb_range(target, sizeof(ADD_SIXTEEN));
        } else if (calls == 6) {
            cpu->stop();
        }
    };

    cpu->clear_instruction_cache();
    execute(dc, p);
    cpu->system_call_handler = previous_handler;

    const std::uint32_t r0 = cpu->get_reg(0);
    if (calls != 6 || r0 != 2 * 1 + 3 * 16) {
        std::printf("[DIVERGENCE] block-link-imb: r0=%u after %u SVCs, expected %u -- a branch "
                    "reused a link into a flushed translation\n",
            r0, calls, 2 * 1 + 3 * 16);
        return 1;
    }
    return 0;
}

// VFP: the host-float fast path against dynarmic's own VFP implementation.
std::uint32_t suite_vfp(backend_env &dc, backend_env &da, std::uint32_t base_seed,
    std::uint32_t count, coverage &cov) {
    // Single-precision arithmetic and compares over s8..s15, then store the bank.
    static constexpr std::uint32_t vfp_ops[] = {
        0xEE344A05u, // vadd.f32 s8, s8, s10
        0xEE344A45u, // vsub.f32 s8, s8, s10
        0xEE244A85u, // vmul.f32 s8, s9, s10
        0xEE844A85u, // vdiv.f32 s8, s9, s10
        0xEE044A85u, // vmla.f32 s8, s9, s10
        0xEE044AC5u, // vmls.f32 s8, s9, s10
        0xEEB04AC5u, // vabs.f32 s8, s10
        0xEEB14A45u, // vneg.f32 s8, s10
        0xEE144A85u, // vnmls.f32 s8, s9, s10
        0xEE144AC5u, // vnmla.f32 s8, s9, s10
        0xEE244AC5u, // vnmul.f32 s8, s9, s10
        0xEEB44A45u, // vcmp.f32 s8, s10
        0xEEB44AC5u, // vcmpe.f32 s8, s10
        0xEEB54A40u, // vcmp.f32 s8, #0
    };

    std::uint32_t failures = 0;
    for (std::uint32_t i = 0; i < count && failures < 10; i++) {
        const std::uint32_t seed = base_seed + i;
        rng r(seed);

        program p;
        p.addr = PROG_CODE_LO;
        p.thumb = false;
        p.kind = "vfp";
        set_common_init(p, r);
        for (int v = 8; v < 16; v++) p.vfp_init[v] = random_normal_f32(r);

        if (r.flip()) {
            // Exercise both incoming states of the cumulative inexact flag.
            push32(p.code, 0xe3a05010u); // mov r5, #0x10
            push32(p.code, 0xeee15a10u); // vmsr fpscr, r5
        }
        push32(p.code, 0xeef14a10u); // vmrs r4, fpscr
        const std::uint32_t len = 4 + r.range(12);
        for (std::uint32_t n = 0; n < len; n++) {
            push32(p.code, vfp_ops[r.range(sizeof(vfp_ops) / sizeof(vfp_ops[0]))]);
        }
        // The d4-d5 reload below overwrites s8, so preserve the arithmetic result in r6.
        push32(p.code, 0xee146a10u); // vmov r6, s8
        push32(p.code, 0xeef1fa10u); // vmrs APSR_nzcv, fpscr
        push32(p.code, 0xee000a10u); // vmov s0, r0
        push32(p.code, 0xeeb81bc0u); // vcvt.f64.s32 d1, s0
        push32(p.code, 0xeeb82b40u); // vcvt.f64.u32 d2, s0
        push32(p.code, 0xec532b11u); // vmov r2, r3, d1
        push32(p.code, 0xed892b02u); // vstr d2, [r9, #8]
        push32(p.code, 0xed993b02u); // vldr d3, [r9, #8]
        if (std::string_view(dc.name) == "ekalynx")
            push32(p.code, 0xeef14a10u); // Read cumulative exceptions after rounding.
        push32(p.code, 0xeca92b04u); // vstmia r9!, {d2-d3}
        push32(p.code, 0xed394b04u); // vldmdb r9!, {d4-d5}
        // Spill the bank so a divergence also shows up in memory.
        push32(p.code, 0xED894A00u); // vstr s8, [r9]
        push32(p.code, 0xEDC94A01u); // vstr s9, [r9, #4]
        push32(p.code, 0xEAFFFFFEu);

        p.budget = len * 4 + 64;
        if (!run_pair("vfp", dc, da, p, seed, true, cov)) failures++;
    }
    return failures;
}

bool check_arm_load_pair(unsigned budget) {
    auto env = make_interpreter_env(true);
    program p;
    p.budget = budget;
    p.init[0] = PROG_DATA_PTR;
    p.init[1] = 0x12345678;
    p.init[2] = 0x87654321;
    push32(p.code, 0xe5901000); // LDR r1, [r0]
    push32(p.code, 0xe5912004); // LDR r2, [r1, #4]
    install(*env, p);
    const std::uint32_t first = PROG_DATA_PTR + 4096;
    std::memcpy(env->mem.data() + PROG_DATA_PTR, &first, sizeof(first));
    env->cpu->set_tlb_page(p.addr, env->mem.data() + p.addr, prot_read_write_exec);
    env->cpu->set_tlb_page(PROG_DATA_PTR, env->mem.data() + PROG_DATA_PTR, prot_read_write_exec);

    unsigned reads = 0, faults = 0;
    bool valid = true;
    env->cpu->read_32bit = [&](address addr, std::uint32_t *) {
        ++reads;
        valid &= addr == first + 4 && env->cpu->get_pc() == p.addr + 4
            && env->cpu->get_reg(1) == first;
        return false;
    };
    env->cpu->exception_handler = [&](exception_type type, address addr) {
        ++faults;
        valid &= type == exception_type_access_violation_read && addr == first + 4;
        env->cpu->stop();
        return false;
    };
    const auto state = execute(*env, p);
    return valid && reads == budget - 1 && faults == budget - 1 && state.reg[1] == first
        && state.reg[15] == p.addr + 4 * budget && env->cpu->get_num_instruction_executed() == budget
        && (budget != 1 || state.reg[2] == p.init[2]);
}

bool check_arm_straight_block(unsigned budget, bool fault, bool retry) {
    auto env = make_interpreter_env(true);
    program p;
    p.budget = budget;
    p.init[0] = PROG_DATA_PTR;
    p.init[1] = 1;
    p.init[4] = PROG_DATA_PTR + 4096;
    for (const auto bits : {
             0xe1a02101u, // MOV r2, r1, LSL #2
             0xe19030b2u, // LDRH r3, [r0, r2]
             0xe0333001u, // EORS r3, r3, r1
             0xe18430b2u, // STRH r3, [r4, r2]
             0xe2855001u }) // ADD r5, r5, #1
        push32(p.code, bits);
    install(*env, p);
    const auto dest = p.init[4] + 4;
    env->mem[PROG_DATA_PTR + 4] = 1;
    env->mem[dest] = 0x5a;
    env->cpu->set_tlb_page(p.addr, env->mem.data() + p.addr, prot_read_write_exec);
    env->cpu->set_tlb_page(PROG_DATA_PTR, env->mem.data() + PROG_DATA_PTR, prot_read_write_exec);

    unsigned faults = 0, writes = 0;
    bool valid = true;
    if (!fault)
        env->cpu->set_tlb_page(p.init[4], env->mem.data() + p.init[4], prot_read_write_exec);
    else {
        env->cpu->write_16bit = [&](address addr, std::uint16_t *value) {
            valid &= addr == dest && *value == 0 && env->cpu->get_pc() == p.addr + 12
                && env->cpu->get_cpsr() == 0x40000010;
            if (++writes != 2)
                return false;
            std::memcpy(env->mem.data() + dest, value, sizeof(*value));
            return true;
        };
        env->cpu->exception_handler = [&](exception_type type, address addr) {
            ++faults;
            valid &= type == exception_type_access_violation_write && addr == dest;
            env->cpu->stop();
            return retry;
        };
    }
    const auto state = execute(*env, p);
    const auto retired = fault ? 4u : budget;
    return valid && state.reg[2] == 4 && state.reg[3] == (budget == 2 ? 1u : 0u)
        && state.cpsr == (budget >= 3 ? 0x40000010u : 0x10u)
        && state.reg[5] == unsigned(retired == 5) && state.reg[15] == p.addr + 4 * retired
        && env->cpu->get_num_instruction_executed() == retired
        && env->mem[dest] == ((budget >= 4 && (!fault || retry)) ? 0 : 0x5a)
        && faults == unsigned(fault) && writes == unsigned(fault) + unsigned(retry);
}

bool check_thumb_memory_fault(bool store, bool retry, bool writeback, bool ekalynx) {
    auto env = make_interpreter_env(ekalynx);
    program p;
    p.thumb = true;
    p.budget = 5;
    p.init[1] = PROG_DATA_PTR;
    // MOVS, SUBS set N and clear C. The transfer must not change those flags.
    const int transfer = writeback ? (store ? 0xc101 : 0xc901) : (store ? 0x6008 : 0x6808);
    for (std::uint16_t hw : { 0x2000, 0x3801, transfer, 0x2201, 0x2302, 0xe7fe })
        push16(p.code, hw);
    install(*env, p);
    unsigned accesses = 0, faults = 0;
    bool valid = true;
    const auto access = [&](address addr, std::uint32_t *value) {
        ++accesses;
        valid &= addr == PROG_DATA_PTR && env->cpu->get_pc() == p.addr + 4
            && env->cpu->get_reg(1) == PROG_DATA_PTR + (writeback ? 4 : 0);
        if (store)
            valid &= *value == 0xffffffffu;
        else if (accesses == 2)
            *value = 0x56781234;
        return accesses == 2;
    };
    env->cpu->read_32bit = access;
    env->cpu->write_32bit = access;
    env->cpu->exception_handler = [&](exception_type type, address addr) {
        ++faults;
        valid &= addr == PROG_DATA_PTR && env->cpu->get_pc() == p.addr + 4
            && type == (store ? exception_type_access_violation_write : exception_type_access_violation_read);
        env->cpu->stop();
        return retry;
    };
    const auto state = execute(*env, p);
    valid &= faults == 1 && accesses == (retry ? 2u : 1u) && state.reg[15] == p.addr + 6
        && (state.cpsr >> 28) == 8 && state.reg[2] == 0 && state.reg[3] == 0
        && state.reg[0] == (store ? 0xffffffffu : (retry ? 0x56781234u : 0u));
    if (!valid)
        std::printf("[FAIL] Thumb block fault store=%d retry=%d pc=%08x cpsr=%08x accesses=%u\n",
            store, retry, state.reg[15], state.cpsr, accesses);
    return valid;
}

std::uint32_t check_msr_fields(backend_env &env) {
    std::uint32_t failures = 0;
    for (unsigned fields = 1; fields <= 15; ++fields) {
        for (bool immediate : { false, true }) {
            program p;
            p.init[0] = 0xffffffff;
            p.init[1] = PROG_DATA_PTR;
            std::uint32_t word = 0x12345678;
            env.cpu->write_32bit(p.init[1], &word);
            push32(p.code, (immediate ? 0xe320fc02u : 0xe120f000u) | (fields << 16)); // #0x200 or r0
            push32(p.code, 0xe5912000); // LDR r2, [r1]
            push32(p.code, 0xe10f3000); // MRS r3, CPSR
            p.budget = 3;
            install(env, p);
            env.cpu->imb_range(p.addr, p.code.size());
            const bool big_endian = fields & 2;
            const auto expected = 0x10u | (big_endian ? 0x200u : 0u)
                | (!immediate && (fields & 4) ? 0xf0000u : 0u)
                | (!immediate && (fields & 8) ? 0xf8000000u : 0u);
            const auto state = execute(env, p);
            if (state.reg[2] != (big_endian ? 0x78563412u : word) || state.reg[3] != expected
                || state.cpsr != expected || state.reg[15] != p.addr + 12) {
                std::printf("[FAIL] MSR fields=%x immediate=%d\n", fields, immediate);
                ++failures;
            }
        }
    }
    return failures;
}

std::uint32_t check_exclusive_doubleword(backend_env &env, const char *name) {
    program p;
    p.init[1] = PROG_DATA_PTR;
    p.init[4] = 0x11223344;
    p.init[5] = 0x55667788;
    std::uint64_t initial = 0xbbbbbbbbaaaaaaaaull;
    env.cpu->write_64bit(PROG_DATA_PTR, &initial);
    push32(p.code, 0xe1b12f9f); // LDREXD r2, r3, [r1]
    push32(p.code, 0xe1a10f94); // STREXD r0, r4, r5, [r1]
    p.budget = 2;
    // dyncom goes through the monitor, dynarmic through the core.
    const auto compare_and_store = [&env](address a, std::uint64_t value, std::uint64_t expected) {
        std::uint64_t old;
        return env.cpu->read_64bit(a, &old) && old == expected && env.cpu->write_64bit(a, &value) ? 1 : 0;
    };
    env.monitor->read_64bit = [](core *c, address a, std::uint64_t *v) { return c->read_64bit(a, v); };
    env.monitor->write_64bit = [&](core *, address a, std::uint64_t value, std::uint64_t expected) {
        return compare_and_store(a, value, expected);
    };
    env.cpu->exclusive_write_64bit = compare_and_store;
    install(env, p);
    env.cpu->imb_range(p.addr, p.code.size());
    const auto state = execute(env, p);
    env.monitor->read_64bit = {};
    env.monitor->write_64bit = {};
    env.cpu->exclusive_write_64bit = {};
    std::uint64_t stored = 0;
    env.cpu->read_64bit(PROG_DATA_PTR, &stored);
    if (state.reg[0] != 0 || state.reg[2] != 0xaaaaaaaa || state.reg[3] != 0xbbbbbbbb
        || stored != 0x5566778811223344ull) {
        std::printf("[FAIL] %s LDREXD/STREXD stored %016llx status %u\n", name,
            static_cast<unsigned long long>(stored), state.reg[0]);
        return 1;
    }
    return 0;
}

std::uint32_t check_vfp_format_word(backend_env &env) {
    std::uint32_t failures = 0;
    for (bool big_endian : { false, true }) {
        program p;
        p.init[0] = PROG_DATA_PTR + 20;
        p.init[1] = PROG_DATA_PTR;
        for (unsigned i = 0; i < 4; ++i)
            p.vfp_init[i] = 0x10203040u * (i + 1);
        p.vfp_init[8] = 0xabcdef01;
        std::uint32_t padding = 0xdeadbeef;
        env.cpu->write_32bit(PROG_DATA_PTR + 16, &padding);
        push32(p.code, big_endian ? 0xf1010200 : 0xf1010000); // SETEND
        push32(p.code, 0xed200b05); // FSTMDBX r0!, {d0-d1}
        push32(p.code, 0xecb12b05); // FLDMIAX r1!, {d2-d3}
        p.budget = 3;
        install(env, p);
        env.cpu->imb_range(p.addr, p.code.size());
        const auto state = execute(env, p);
        std::uint32_t first, last;
        env.cpu->read_32bit(PROG_DATA_PTR, &first);
        env.cpu->read_32bit(PROG_DATA_PTR + 16, &last);
        if (state.reg[0] != PROG_DATA_PTR || state.reg[1] != PROG_DATA_PTR + 20 || last != padding
            || first != (big_endian ? 0x80604020u : 0x10203040u)
            || std::memcmp(state.vfp + 4, p.vfp_init, 4 * sizeof(first)) || state.vfp[8] != p.vfp_init[8]) {
            std::printf("[FAIL] legacy VFP format word, big endian=%d\n", big_endian);
            ++failures;
        }
    }
    return failures;
}

std::uint32_t check_user_instructions(backend_env &dc, backend_env &da, bool ekalynx, std::uint32_t base_seed,
    coverage &cov) {
    std::uint32_t failures = 0;
    for (unsigned hint = 0; hint < 256; ++hint) {
        std::uint32_t normalized, size;
        const auto status = TranslateThumbInstruction(0, 0xbf00 | hint, &normalized, &size);
        if ((hint & 15) == 0 && hint <= 0x40) {
            if (status == ThumbDecodeStatus::UNDEFINED || normalized != (0xe320f000 | (hint >> 4)))
                ++failures;
        } else if (status != ThumbDecodeStatus::UNDEFINED) {
            ++failures;
        }
    }
    {
        program p;
        p.thumb = true;
        push16(p.code, 0x2007); // MOVS r0, #7
        push16(p.code, 0xbf00); // NOP
        push16(p.code, 0xbf08); // IT is outside the emulated Thumb-1 profile.
        install(dc, p);
        dc.cpu->imb_range(p.addr, p.code.size());
        dc.exceptions = 0;
        p.budget = 2;
        const auto prefix = execute(dc, p);
        if (dc.exceptions || prefix.reg[0] != 7 || prefix.reg[15] != p.addr + 4) {
            std::printf("[FAIL] Thumb hint prefix r0=%u pc=%x expected=%x exceptions=%llu\n",
                prefix.reg[0], prefix.reg[15], p.addr + 4, static_cast<unsigned long long>(dc.exceptions));
            ++failures;
        }
        dc.cpu->run(1);
        if (dc.exceptions != 1 || dc.last_exception != exception_type_undefined_inst
            || dc.last_exception_pc != p.addr + 4) {
            std::printf("[FAIL] Thumb undefined pc=%x expected=%x exceptions=%llu\n",
                dc.last_exception_pc, p.addr + 4, static_cast<unsigned long long>(dc.exceptions));
            ++failures;
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "dual-multiply";
        p.init[1] = 0x80007fff;
        p.init[2] = 0xfffd0005;
        p.init[3] = 0x7fffffff;
        for (auto base : { 0xe7003211u, 0xe700f211u, 0xe7410312u }) {
            for (auto variant : { 0u, 32u, 64u, 96u }) {
                p.code.clear();
                push32(p.code, base | variant);
                p.budget = 1;
                if (!run_pair(p.kind, dc, da, p, base_seed, true, cov, true))
                    ++failures;
            }
        }
        p.code.clear();
        p.init[0] = 0x80051234;
        p.init[1] = 0xc008abcd;
        for (auto bits : {
                 0xe12cf000u, // MSR CPSR_fs, r0
                 0xe328f102u, // MSR CPSR_f, #0x80000000
                 0xec410a30u, // VMOV s1, s2, r0, r1
                 0xec532a30u, // VMOV r2, r3, s1, s2
                 0xee213b10u, // VMOV d1[1], r3
                 0xee314b10u, // VMOV r4, d1[1]
                 0xe10f5000u }) // MRS r5, CPSR
            push32(p.code, bits);
        p.budget = 7;
        install(dc, p);
        dc.cpu->imb_range(p.addr, p.code.size());
        const auto moved = execute(dc, p);
        if (moved.reg[2] != p.init[0] || moved.reg[3] != p.init[1] || moved.vfp[3] != p.init[1]
            || moved.reg[4] != p.init[1] || moved.reg[5] != 0x80050010)
            ++failures;

        p.code.clear();
        p.init[1] = PROG_DATA_PTR;
        p.init[2] = 0xffff8001;
        for (auto bits : {
                 0xe1c120b0u, // STRH r2, [r1]
                 0xe0f100f2u, // LDRSHT r0, [r1], #2
                 0xee1d3f70u, // MRC TPIDRURO
                 0xeef04a10u, // VMRS r4, FPSID
                 0xeef75a10u, // VMRS r5, MVFR0
                 0xeef66a10u, // VMRS r6, MVFR1
                 0xf10c0080u, // CPSID i in User mode
                 0xe320f003u }) // WFI
            push32(p.code, bits);
        p.budget = 8;
        install(dc, p);
        dc.cpu->imb_range(p.addr, p.code.size());
        const auto status = execute(dc, p);
        if (status.reg[0] != 0xffff8001 || status.reg[1] != PROG_DATA_PTR + 2 || status.reg[3]
            || status.reg[4] != 0x410120b4 || status.reg[5] != 0x11111111 || status.reg[6]
            || status.cpsr != 0x10 || status.reg[15] != p.addr + 32)
            ++failures;

        p.init[1] = 0xc008abcd;
        p.code.clear();
        p.init[2] = PROG_DATA_PTR;
        push32(p.code, 0xe1020091); // SWP r0, r1, [r2]
        push32(p.code, 0xe1423090); // SWPB r3, r0, [r2]
        p.budget = 2;
        unsigned attempts = 0;
        dc.cpu->exclusive_write_32bit = [&](address addr, std::uint32_t value, std::uint32_t old) {
            if (++attempts == 1) {
                std::uint32_t concurrent = 0x12345678;
                dc.cpu->write_32bit(addr, &concurrent);
                return 0;
            }
            return old == 0x12345678 && dc.cpu->write_32bit(addr, &value) ? 1 : -1;
        };
        dc.cpu->exclusive_write_8bit = [&](address addr, std::uint8_t value, std::uint8_t old) {
            return old == std::uint8_t(p.init[1]) && dc.cpu->write_8bit(addr, &value) ? 1 : -1;
        };
        install(dc, p);
        dc.cpu->imb_range(p.addr, p.code.size());
        const auto swapped = execute(dc, p);
        std::uint32_t stored;
        dc.cpu->read_32bit(PROG_DATA_PTR, &stored);
        if (attempts != 2 || swapped.reg[0] != 0x12345678 || swapped.reg[3] != std::uint8_t(p.init[1])
            || stored != ((p.init[1] & ~255u) | 0x78))
            ++failures;
        dc.cpu->exclusive_write_32bit = {};
        dc.cpu->exclusive_write_8bit = {};
    }
    return failures;
}

} // namespace

int main(int argc, char **argv) {
    // Without this every LOG_* in the code under test dereferences a null
    // `log::filterings` (the non-scripting COND_CHECK does not guard it), so
    // any interpreter path that logs would take the harness down instead of
    // reporting. Diagnostics are then muted, because the cases below execute
    // instructions the interpreter is *expected* to complain about; the harness
    // prints its own message when one of them fails.
    eka2l1::log::setup_log(nullptr);
    eka2l1::log::filterings->reset_all(spdlog::level::critical);

    std::uint32_t base_seed = 1;
    std::uint32_t count = 200000;
    if (argc > 1) base_seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 0));
    if (argc > 2) count = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 0));

    std::printf("dyncom_difftest: phase 1 (golden model, single instruction): "
                "data-processing + load/store + ldm/stm + halfword, %u cases from seed %u\n",
        count, base_seed);

    const bool ekalynx = argc > 3 && std::string_view(argv[3]) == "ekalynx";
    diff_env env_a, env_b;
    auto core_a = wire_core(env_a, std::make_unique<dyncom_core>(&env_a.monitor, PAGE_BITS));
    auto core_b = wire_core(env_b, std::make_unique<dyncom_core>(&env_b.monitor, PAGE_BITS));
    auto candidate = ekalynx ? wire_core(env_b, make_ekalynx_interpreter(&env_b.monitor)) : nullptr;
    core &integer_core = ekalynx ? *candidate : static_cast<core &>(*core_b);
    std::vector<std::uint8_t> golden_mem(MEM_SIZE, 0);

    std::uint32_t failures = 0;
    auto window_eq = [](const std::vector<std::uint8_t> &x, const std::vector<std::uint8_t> &y) {
        return std::memcmp(x.data() + LS_DATA_LO, y.data() + LS_DATA_LO, LS_DATA_HI - LS_DATA_LO) == 0;
    };

    for (std::uint32_t i = 0; i < count; i++) {
        const std::uint32_t seed = base_seed + i;
        rng r(seed);

        cpu_state init = gen_state(r);
        const std::uint32_t kind = r.range(5); // 0,1 data-proc; 2 single; 3 ldm/stm; 4 halfword
        const bool touches_mem = (kind >= 2);
        std::uint32_t inst;
        const char *kind_name;
        if (kind < 2) {
            inst = gen_data_processing(r);
            kind_name = "dyncom != golden";
        } else if (kind == 2) {
            inst = gen_load_store(r, init);
            kind_name = "dyncom != golden (load/store)";
        } else if (kind == 3) {
            inst = gen_ldm_stm(r, init);
            kind_name = "dyncom != golden (ldm/stm)";
        } else {
            inst = gen_halfword(r, init);
            kind_name = "dyncom != golden (halfword)";
        }

        // Place the instruction at PC 0 in both envs and seed the data window
        // identically in A, B and the golden image (memory-touching cases only).
        std::memcpy(env_a.mem.data(), &inst, 4);
        std::memcpy(env_b.mem.data(), &inst, 4);
        if (touches_mem) {
            for (std::uint32_t a = LS_DATA_LO; a < LS_DATA_HI; a += 4) {
                const std::uint32_t w = r.u32();
                std::memcpy(env_a.mem.data() + a, &w, 4);
                std::memcpy(env_b.mem.data() + a, &w, 4);
                std::memcpy(golden_mem.data() + a, &w, 4);
            }
        }

        core_a->imb_range(0, 8);
        integer_core.imb_range(0, 8);

        if (ekalynx && (i & 1))
            integer_core.set_tlb_page(0, env_b.mem.data(), prot_read_write_exec);
        else if (ekalynx)
            integer_core.dirty_tlb_page(0);

        write_state(*core_a, init);
        write_state(integer_core, init);

        core_a->set_pc(0);
        integer_core.set_pc(0);
        core_a->run(1);
        integer_core.run(1);

        const cpu_state got_a = read_state(*core_a);
        const cpu_state got_b = read_state(integer_core);
        cpu_state golden;
        if (kind < 2) {
            golden = golden_data_processing(inst, init);
        } else if (kind == 2) {
            golden = golden_load_store(inst, init, golden_mem.data());
        } else if (kind == 3) {
            golden = golden_ldm_stm(inst, init, golden_mem.data());
        } else {
            golden = golden_halfword(inst, init, golden_mem.data());
        }

        // (a) dyncom vs the independent golden model (registers + memory).
        if (!(got_a == golden) || (touches_mem && !window_eq(env_a.mem, golden_mem))) {
            report_mismatch(kind_name, inst, seed, golden, got_a);
            if (++failures >= 20) break;
            continue;
        }
        // (b) self-A/B (determinism today; a flag-gated optimization later).
        if (!(got_a == got_b) || (touches_mem && !window_eq(env_a.mem, env_b.mem))) {
            report_mismatch("core A != core B", inst, seed, got_a, got_b);
            if (++failures >= 20) break;
        }
    }

    failures += run_vfp_mac_differential(env_a, env_b, *core_a, *core_b,
        base_seed, count);
    failures += run_vfp_single_differential(env_a, env_b, *core_a, *core_b,
        base_seed, count);
    failures += benchmark_vfp_mac(env_a, env_b, *core_a, *core_b);

    // Negative control: prove the comparator catches a deliberate divergence.
    {
        cpu_state x{}, y{};
        y.reg[3] = 1;
        if (x == y) {
            std::printf("[HARNESS BUG] comparator failed to detect an injected divergence\n");
            failures++;
        }
    }

    // -----------------------------------------------------------------------
    // Phase 2: whole programs, dyncom vs dynarmic.
    // -----------------------------------------------------------------------
    std::printf("dyncom_difftest: phase 2 (dynarmic oracle, whole programs)\n");

    auto dc = make_interpreter_env(ekalynx);
    if (ekalynx) {
        program p;
        p.init[0] = PROG_DATA_PTR;
        p.init[1] = 0xaabbccdd;
        p.budget = 2;
        push32(p.code, 0xe1902f9f); // LDREX r2, [r0]
        push32(p.code, 0xe1803f91); // STREX r3, r1, [r0]
        bool correct_core = true;
        dc->monitor->read_32bit = [&](core *c, address a, std::uint32_t *v) {
            correct_core &= c == dc->cpu.get();
            return c->read_32bit(a, v);
        };
        dc->monitor->write_32bit = [&](core *c, address a, std::uint32_t value, std::uint32_t expected) {
            correct_core &= c == dc->cpu.get();
            std::uint32_t old;
            return c->read_32bit(a, &old) && old == expected && c->write_32bit(a, &value) ? 1 : 0;
        };
        install(*dc, p);
        const auto state = execute(*dc, p);
        std::uint32_t stored;
        dc->cpu->read_32bit(PROG_DATA_PTR, &stored);
        if (!correct_core || state.reg[3] != 0 || stored != p.init[1]) {
            std::puts("[FAIL] exclusive access must use the scheduled core's address space");
            ++failures;
        }
        dc->monitor->read_32bit = {};
        dc->monitor->write_32bit = {};
    }
    auto da = make_dynarmic_env();
    coverage cov;

    {
        program p;
        p.init[3] = 0x12345678;
        p.budget = 1;
        push32(p.code, 0xee1d3f70); // MRC r3, TPIDRURO
        install(*da, p);
        const auto state = execute(*da, p);
        if (state.reg[3] != 0) {
            std::puts("[FAIL] Dynarmic TPIDRURO initial value");
            ++failures;
        }
    }

    failures += check_exclusive_doubleword(*dc, "dyncom");
    failures += check_exclusive_doubleword(*da, "dynarmic");
    failures += check_user_instructions(*dc, *da, ekalynx, base_seed, cov);
    if (ekalynx) {
        for (unsigned budget : { 1u, 2u }) {
            if (!check_arm_load_pair(budget)) {
                std::printf("[FAIL] ARM load pair with budget %u\n", budget);
                ++failures;
            }
        }
        for (unsigned budget = 1; budget <= 5; ++budget) {
            if (!check_arm_straight_block(budget, false, false)) {
                std::printf("[FAIL] ARM straight block with budget %u\n", budget);
                ++failures;
            }
        }
        for (bool retry : { false, true }) {
            if (!check_arm_straight_block(5, true, retry)) {
                std::printf("[FAIL] ARM straight block fault retry=%d\n", retry);
                ++failures;
            }
        }
        failures += check_msr_fields(*dc);
        failures += check_vfp_format_word(*dc);
    }

    const std::uint32_t programs = (count / 200 < 4) ? 4 : (count / 200);
    const std::uint32_t rounds = (programs / 8 < 2) ? 2 : (programs / 8);

    struct suite_result {
        const char *name;
        std::uint32_t failures;
    };
    const suite_result results[] = {
        { "cold  ", suite_cold(*dc, *da, base_seed, programs, cov) },
        { "arena ", suite_arena(*dc, *da, base_seed, rounds, cov) },
        { "asid  ", suite_asid(*dc, *da, base_seed, rounds * 4, cov) },
        { "loops ", suite_loops(*dc, *da, base_seed, programs / 2 + 4, cov) },
        { "vfp   ", suite_vfp(*dc, *da, base_seed, programs / 2 + 4, cov) },
    };
    {
        program shifts;
        shifts.thumb = true;
        shifts.kind = "shift-pair";
        for (const std::uint16_t hw : { 0x46c0, 0x0508, 0x0d02, 0x06d0, 0x0800, 0xe7fe })
            push16(shifts.code, hw);
        shifts.init[1] = 0x12345abcu;
        for (unsigned budget = 1; budget <= 6; ++budget) {
            shifts.budget = budget;
            if (!run_pair("shift-pair", *dc, *da, shifts, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "shifted-arithmetic";
        for (const auto bits : {
                 0xe071c320u, // RSBS ip, r1, r0, LSR #6
                 0x20400301u, // SUBCS r0, r0, r1, LSL #6
                 0xe0a22002u, // ADC r2, r2, r2
                 0xe1a03142u, // ASR r3, r2, #2
                 0xe1a04223u, // LSR r4, r3, #4
                 0xeafffffeu })
            push32(p.code, bits);
        for (const auto divisor : { 0u, 1u, 0x7fffffffu, 0x80000000u, 0xffffffffu }) {
            p.init[0] = 0x80000000u;
            p.init[1] = divisor;
            p.init[2] = 0x40000001u;
            for (p.budget = 1; p.budget <= 5; ++p.budget) {
                if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                    ++failures;
            }
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "halfword-stride";
        p.init[0] = PROG_DATA_PTR;
        p.init[1] = PROG_DATA_PTR + 4;
        p.init[2] = 0x8003;
        p.init[4] = 3;
        p.init[5] = 2;
        for (const auto bits : {
                 0xe1c020b0u, // STRH r2, [r0]
                 0xe0d030f2u, // LDRSH r3, [r0], #2
                 0xe0030394u, // MUL r3, r4, r3
                 0xe04130b2u, // STRH r3, [r1], #-2
                 0xe1d110b2u, // LDRH r1, [r1, #2]
                 0xe18030b5u, // STRH r3, [r0, r5]
                 0xe19050b5u, // LDRH r5, [r0, r5]
                 0xeafffffeu })
            push32(p.code, bits);
        for (p.budget = 1; p.budget <= 7; ++p.budget) {
            if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "arm-jump-table";
        push32(p.code, 0xe2000003); // AND r0, r0, #3
        push32(p.code, 0xe3500001); // CMP r0, #1
        push32(p.code, 0x979ff100); // LDRLS pc, [pc, r0, LSL #2]
        push32(p.code, 0xea000003); // B to the ARM target
        push32(p.code, p.addr + 32);
        push32(p.code, p.addr + 25);
        push16(p.code, 0x2107); // MOVS r1, #7
        push16(p.code, 0xe7fe);
        push32(p.code, 0xe1a00000);
        push32(p.code, 0xe3110102); // TST r1, #0x80000000
        push32(p.code, 0xe0c43291); // SMULL r3, r4, r1, r2
        push32(p.code, 0xe0214293); // MLA r1, r3, r2, r4
        push32(p.code, 0xeafffffe);
        p.init[1] = 0x80000003u;
        p.init[2] = 7;
        for (const auto index : { 4u, 5u, 6u }) {
            p.init[0] = index;
            for (p.budget = 1; p.budget <= 8; ++p.budget) {
                if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                    ++failures;
            }
        }
    }
    if (ekalynx) {
        // Each kind of control transfer leaves the decoded page in one direction or the other.
        program p;
        p.kind = "arm-page-exit";
        p.addr = PROG_CODE_LO + 0x1000 - 32;
        for (const auto bits : {
                 0xea000008u, // B to the next page
                 0xe1a00000u,
                 0xe28f4028u, // ADD r4, pc, #40
                 0xe1a0f004u, // MOV pc, r4 to the next page
                 0xe3a0da09u, // MOV sp, #0x9000
                 0xe28f502cu, // ADD r5, pc, #44
                 0xe92d0020u, // STMFD sp!, {r5}
                 0xe8bd8000u, // LDMFD sp!, {pc} to the next page
                 0xe1a00000u,
                 0xe1a00000u,
                 0xe3a00001u, // MOV r0, #1
                 0xe24f302cu, // SUB r3, pc, #44
                 0xe12fff13u, // BX r3 to the previous page
                 0xe1a00000u,
                 0xe1500000u, // CMP r0, r0
                 0x0afffff3u, // BEQ to the previous page
                 0xe1a00000u,
                 0xe1a00000u,
                 0xeafffffeu })
            push32(p.code, bits);
        for (p.budget = 1; p.budget <= 16; ++p.budget) {
            if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "thumb-page-exit";
        p.thumb = true;
        p.addr = PROG_CODE_LO + 0x1000 - 32;
        for (const std::uint16_t bits : {
                 0xe012u, // B to the next page
                 0x46c0u,
                 0xa40au, // ADR r4, pc, #40
                 0x3401u, // ADDS r4, #1
                 0x4720u, // BX r4 to the next page
                 0xb500u, // PUSH {lr}
                 0xbd00u, // POP {pc} to the next page
                 0x46c0u,
                 0x2000u, // MOVS r0, #0
                 0xd016u, // BEQ to the next page
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x46c0u,
                 0x2001u, // MOVS r0, #1
                 0x4280u, // CMP r0, r0
                 0xd0eau, // BEQ to the previous page
                 0x46c0u,
                 0x2190u, // MOVS r1, #0x90
                 0x0209u, // LSLS r1, r1, #8
                 0x468du, // MOV sp, r1
                 0xa603u, // ADR r6, pc, #12
                 0x3601u, // ADDS r6, #1
                 0x46b6u, // MOV lr, r6
                 0x1c27u, // ADDS r7, r4, #0
                 0x3f26u, // SUBS r7, #38
                 0x4738u, // BX r7 to the previous page
                 0xe7feu,
                 0xe7e4u, // B to the previous page
             })
            push16(p.code, bits);
        for (p.budget = 1; p.budget <= 24; ++p.budget) {
            if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        program p;
        p.kind = "vfp-page-transfer";
        p.init[0] = (PROG_DATA_PTR & ~4095u) + 4092;
        p.init[1] = 0x76543210;
        p.init[2] = 0x89abcdef;
        push32(p.code, 0xec421b10); // VMOV d0, r1, r2
        push32(p.code, 0xeca00b02); // VSTMIA r0!, {d0} across the page boundary
        push32(p.code, 0xed301b02); // VLDMDB r0!, {d1}
        push32(p.code, 0xed9f2a00); // VLDR s4, [pc]
        push32(p.code, 0xea000000);
        push32(p.code, 0xdeadbeef);
        push32(p.code, 0xed802a03); // VSTR s4, [r0, #12]
        push32(p.code, 0xeafffffe);
        for (p.budget = 1; p.budget <= 7; ++p.budget) {
            if (!run_pair(p.kind, *dc, *da, p, base_seed, true, cov, true))
                ++failures;
        }
    }
    auto span_core = make_interpreter_env(ekalynx);
    for (const unsigned offset : { 0u, 0xff6u }) {
        program span;
        span.thumb = true;
        span.addr = PROG_CODE_LO + offset;
        span.kind = "thumb-block";
        span.init[1] = PROG_DATA_PTR;
        span.init[13] = PROG_DATA_PTR;
        // LDR, immediate shifts (including #32), ADD/SUB, logical ops, MUL,
        // CMP and a store outside the span; then load a halfword and a stack word.
        for (std::uint16_t hw : { 0x6808, 0x0042, 0x0813, 0x1014, 0x18d5, 0x1ae6,
                 0x1c77, 0x1ef6, 0x4032, 0x407a, 0x4332, 0x437a, 0x2a80, 0x600a,
                 0x880b, 0x33ff, 0x3b80, 0x9c00, 0x2000, 0x0044, 0xe7fe })
            push16(span.code, hw);
        for (unsigned budget = 1; budget <= span.code.size() / 2; ++budget) {
            span.budget = budget;
            if (!run_pair("thumb-block", *span_core, *da, span, base_seed, true, cov, true))
                ++failures;
        }
    }
    program transfers;
    transfers.thumb = true;
    transfers.init[0] = 0xffed1234;
    transfers.init[1] = PROG_DATA_PTR;
    transfers.init[2] = 4;
    transfers.init[13] = PROG_DATA_PTR + 64;
    for (std::uint16_t hw : { 0x5088, 0x588b, 0x5288, 0x5a8c, 0x6048, 0x684d,
             0x8088, 0x888e, 0x90ff, 0x9fff, 0x46be, 0x4477, 0xc101, 0xc908, 0x4800, 0x4b01, 0xe7fe })
        push16(transfers.code, hw);
    for (unsigned budget = 1; budget <= transfers.code.size() / 2; ++budget) {
        transfers.budget = budget;
        if (!run_pair("thumb-transfers", *span_core, *da, transfers, base_seed, true, cov, true))
            ++failures;
    }
    program arithmetic;
    arithmetic.thumb = true;
    arithmetic.init[1] = 1;
    arithmetic.budget = 3;
    for (const auto lhs : { 0u, 0x7fffffffu, 0x80000000u, 0xffffffffu }) {
        arithmetic.init[0] = lhs;
        for (const std::uint16_t hw : { 0x1840, 0x1a40, 0x3001, 0x3801, 0x2801 }) {
            arithmetic.code.clear();
            push16(arithmetic.code, 0x2200); // MOVS r2, #0
            push16(arithmetic.code, 0x2a00); // CMP r2, #0
            push16(arithmetic.code, hw);
            push16(arithmetic.code, 0xe7fe);
            if (!run_pair("thumb-arithmetic-flags", *span_core, *da, arithmetic, base_seed, true, cov, true))
                ++failures;
        }
    }
    program dsp;
    dsp.init[3] = 0x8000ffff;
    dsp.init[4] = 0x7ffffffe;
    dsp.init[5] = 0x7fffffff;
    for (auto bits : { 0xe16f2f14u, 0xe1602014u, 0xe1042053u, 0xe1242053u, 0xe1442053u, 0xe1642053u,
             0xe1620483u, 0xe16204c3u, 0xe16204e3u, 0xe10254a3u, 0xe12204e3u, 0xe12254c3u, 0xe14214e3u,
             0xe6bf2f33u, 0xe6bf2fb3u, 0xe6ff2fb3u, 0xe6a02473u, 0xe6b02873u, 0xe6802c73u,
             0xe6e02073u, 0xe6f02073u, 0xe6c02073u })
        push32(dsp.code, bits);
    for (unsigned budget = 1; budget <= dsp.code.size() / 4; ++budget) {
        dsp.budget = budget;
        if (!run_pair("arm-signed-dsp", *dc, *da, dsp, base_seed, true, cov, true))
            ++failures;
    }
    if (ekalynx) {
        program stack_return;
        stack_return.init[0] = 0x76543210;
        stack_return.init[5] = 0x89abcdef;
        stack_return.init[13] = PROG_DATA_PTR + 64;
        stack_return.init[14] = stack_return.addr + 13;
        push32(stack_return.code, 0xe92d4021); // PUSH {r0, r5, lr}
        push32(stack_return.code, 0xe8bd8014); // POP {r2, r4, pc}
        push32(stack_return.code, 0xeafffffe);
        push16(stack_return.code, 0x3101);
        push16(stack_return.code, 0xe7fe);
        for (unsigned budget = 1; budget <= 4; ++budget) {
            stack_return.budget = budget;
            if (!run_pair("arm-stack-thumb-return", *dc, *da, stack_return, base_seed, true, cov, true))
                ++failures;
        }
        program media;
        media.init[1] = 0x7fff8000;
        media.init[2] = 0x80ff0100;
        media.init[3] = 0xffffff80;
        media.budget = 2;
        for (const auto bits : { 0xe6810412u, 0xe6810052u, 0xe6810452u,
                 0xe6a00011u, 0xe6bf0011u, 0xe6a80051u, 0xe6e00011u, 0xe6ff0051u,
                 0xe6a70f31u, 0xe6af0f31u, 0xe6e00f31u, 0xe6ef0f31u, 0xe780f211u, 0xe7803211u,
                 0xe0403291u, 0xe750f211u, 0xe750f231u, 0xe7503211u, 0xe7503231u, 0xe75032d1u, 0xe75032f1u }) {
            media.code.clear();
            push32(media.code, bits);
            push32(media.code, 0xe10f4000u); // MRS r4, CPSR exposes saturation.
            if (!run_pair("arm-media", *dc, *da, media, base_seed, true, cov, true))
                ++failures;
        }
        program packed;
        packed.init[1] = 0x7f0080ff;
        packed.init[2] = 0x01ff8002;
        packed.budget = 3;
        for (unsigned family : { 1u, 2u, 3u, 5u, 6u, 7u }) {
            for (unsigned shape : { 0u, 1u, 2u, 3u, 4u, 7u }) {
                packed.code.clear();
                push32(packed.code, 0xe6513f92u); // UADD8 sets an incoming GE pattern.
                push32(packed.code, 0xe6010f12u | (family << 20) | (shape << 5));
                push32(packed.code, 0xe6814fb2u); // SEL exposes all four GE bits in r4.
                if (!run_pair("arm-parallel-lanes", *dc, *da, packed, base_seed, true, cov, true))
                    ++failures;
            }
        }
        program endian;
        endian.init[0] = PROG_DATA_PTR;
        endian.init[1] = 0x12345678u;
        for (auto bits : { 0xf1010200u, 0xe5801000u, 0xe5902000u, 0xf1010000u, 0xe5903000u })
            push32(endian.code, bits);
        for (unsigned budget = 1; budget <= endian.code.size() / 4; ++budget) {
            endian.budget = budget;
            if (!run_pair("setend-memory-order", *dc, *da, endian, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        program preserve;
        preserve.thumb = true;
        push16(preserve.code, 0x46c0); // MOV r8, r8 preserves arbitrary incoming NZCV.
        install(*dc, preserve);
        dc->cpu->imb_range(preserve.addr, preserve.code.size());
        dc->cpu->set_pc(preserve.addr);
        dc->cpu->set_cpsr(0xf0000030u);
        dc->cpu->run(1);
        if (dc->cpu->get_cpsr() != 0xf0000030u)
            ++failures;
    }
    for (const auto list : { 0u, 1u, 7u, 0x7cu, 0xffu }) {
        program stack_call;
        stack_call.thumb = true;
        stack_call.init[13] = PROG_DATA_PTR + 64;
        for (auto bits : { 0xf000u, 0xf802u, 0xe7feu, 0x46c0u, 0xb500u | list, 0xbd00u | list })
            push16(stack_call.code, bits);
        for (unsigned reg = 0; reg < 8; ++reg)
            stack_call.init[reg] = 0x11111111u * (reg + 1);
        install(*dc, stack_call);
        dc->cpu->imb_range(stack_call.addr, stack_call.code.size());
        for (unsigned budget = 1; budget <= 5; ++budget) {
            stack_call.budget = budget;
            const auto got = execute(*dc, stack_call);
            const unsigned pcs[] = { 2, 8, 10, 4, 4 };
            const auto stack_bytes = 4 * (std::popcount(list) + 1);
            if (got.reg[15] != stack_call.addr + pcs[budget - 1] ||
                got.reg[14] != stack_call.addr + (budget == 1 ? 4 : 5) ||
                got.reg[13] != stack_call.init[13] - (budget == 3 ? stack_bytes : 0)) {
                std::printf("[FAIL] Thumb-1 call/stack boundary, mask=%x budget=%u\n", list, budget);
                ++failures;
            }
        }
        stack_call.budget = 32;
        if (!run_pair("thumb-call-stack-range", *dc, *da, stack_call, base_seed, true, cov))
            ++failures;
    }
    program dual_transfer;
    dual_transfer.init[0] = PROG_DATA_PTR;
    dual_transfer.init[2] = 0x01234567u;
    dual_transfer.init[3] = 0xfedcba98u;
    for (auto bits : { 0xe1c020f0u, 0xe1c040d0u, 0xe1e020f8u, 0xe04060d8u })
        push32(dual_transfer.code, bits);
    for (unsigned budget = 1; budget <= dual_transfer.code.size() / 4; ++budget) {
        dual_transfer.budget = budget;
        if (!run_pair("arm-double-transfers", *dc, *da, dual_transfer, base_seed, true, cov, true))
            ++failures;
    }
    program pairs;
    pairs.thumb = true;
    pairs.init[0] = 0x80000001;
    pairs.init[1] = 0xffffffff;
    pairs.init[2] = 3;
    // Stop immediately before, between, and after the two operations.
    for (const std::uint16_t first : { 0x0008, 0x4288, 0x0800, 0x0840, 0x0040, 0x4348, 0x1a40, 0x1840, 0x4008 }) {
        for (const std::uint16_t second : { 0x0040, 0xdbfe, 0xd0fe, 0x4008, 0x4048, 0x0802, 0x0840, 0x4348 }) {
            pairs.code.clear();
            for (auto hw : { std::uint16_t(0x2300), first, second, std::uint16_t(0xe7fe) })
                push16(pairs.code, hw);
            for (unsigned budget = 1; budget <= 4; ++budget) {
                pairs.budget = budget;
                if (!run_pair("thumb-pairs", *span_core, *da, pairs, base_seed, true, cov, true))
                    ++failures;
            }
        }
    }
    for (auto base : { PROG_DATA_PTR, (PROG_DATA_PTR | 4095u) - 3 }) {
        program stores;
        stores.init[1] = base;
        stores.init[2] = 0x12345678;
        stores.init[3] = 0x87654321;
        for (const auto word : { 0xe3a00000u, 0xe7a12180u, 0xe5813004u, 0xe1520003u, 0xcafffffeu, 0xeafffffeu })
            push32(stores.code, word);
        for (unsigned budget = 1; budget <= 6; ++budget) {
            stores.budget = budget;
            if (!run_pair("arm-adjacent-stores", *dc, *da, stores, base_seed, true, cov, true))
                ++failures;
        }
    }
    if (ekalynx) {
        for (const auto destination : { PROG_DATA_PTR + 128, (PROG_DATA_PTR | 4095u) - 15,
                 PROG_DATA_PTR + 4 }) {
            program fill;
            fill.init[2] = 0x78563412;
            fill.init[7] = 40;
            fill.init[8] = PROG_DATA_PTR;
            fill.init[10] = destination;
            for (auto bits : {
                     0xe588a000u, 0xe5887004u, // descriptor points to the destination and limit
                     0xe5981000u, 0xe7812100u, // ldr r1,[r8] / str r2,[r1,r0,lsl #2]
                     0xe2800001u, 0xe5983004u, // add r0,#1 / ldr r3,[r8,#4]
                     0xe1500003u, 0xbafffff9u, 0xeafffffeu })
                push32(fill.code, bits);
            for (const auto budget : { 3, 6, 25, 79, 150, 241, 242, 256, 300 }) {
                fill.budget = budget;
                if (!run_pair("arm-counted-fill", *dc, *da, fill, base_seed, true, cov, true))
                    ++failures;
            }
        }
        // Exercise newly specialized ARM ALU, literal load, indexed byte/signed loads,
        // PC-relative ADD/SUB branch folding, and fused compare/test/shift + branch paths.
        {
            program spec;
            spec.init[0] = 0x89abcdefu;
            spec.init[1] = 0x00000003u;
            spec.init[2] = 0xfedcba98u;
            spec.init[3] = 0x00000020u;
            spec.init[4] = PROG_DATA_PTR + 16;
            spec.init[5] = 0x80000000u;
            spec.init[6] = 0x000000ffu;
            spec.init[7] = 0x00000004u;
            for (auto bits : {
                     0xe0008422u, // and r8, r0, r2, lsr #8
                     0xe0009182u, // and r9, r0, r2, lsl #3
                     0xe180a422u, // orr r10, r0, r2, lsr #8
                     0xe380b055u, // orr r11, r0, #0x55
                     0xe220c0aau, // eor r12, r0, #0xaa
                     0xe021e102u, // eor lr, r1, r2, lsl #2
                     0xe2618c01u, // rsb r8, r1, #0x100
                     0xe0619102u, // rsb r9, r1, r2, lsl #2
                     0xe088a220u, // add r10, r8, r0, lsr #4
                     0xe08ab242u, // add r11, r10, r2, asr #4
                     0xe1a0c330u, // lsr r12, r0, r3 (shift 32 -> 0)
                     0xe1a0e352u, // asr lr, r2, r3 (shift 32 -> sign)
                     0xe1a0c130u, // lsr r12, r0, r1 (shift 3)
                     0xe1a0e152u, // asr lr, r2, r1 (shift 3)
                     0xe3750102u, // cmn r5, #0x80000000
                     0xe1520181u, // cmp r2, r1, lsl #3
                     0xe1500242u, // cmp r0, r2, asr #4
                     0xe1100006u, // tst r0, r6
                     0xe2958102u, // adds r8, r5, #0x80000000
                     0xe0959005u, // adds r9, r5, r5
                     0xe051a006u, // subs r10, r1, r6
                     0xe1b0b1a0u, // lsrs r11, r0, #3
                     0xe59f8008u, // ldr r8, [pc, #8]
                     0xe51f9010u, // ldr r9, [pc, #-16]
                     0xe7d4a021u, // ldrb r10, [r4, r1, lsr #0] (LSR #32)
                     0xe7d4b045u, // ldrb r11, [r4, r5, asr #0] (ASR #32)
                     0xe7d4c087u, // ldrb r12, [r4, r7, lsl #1]
                     0xe194e0f1u, // ldrsh lr, [r4, r1]
                     0xe19480d1u, // ldrsb r8, [r4, r1]
                     0xeafffffeu })
                push32(spec.code, bits);
            for (unsigned budget = 1; budget <= spec.code.size() / 4; ++budget) {
                spec.budget = budget;
                if (!run_pair("arm-specialized-alu-loads", *dc, *da, spec, base_seed, true, cov, true))
                    ++failures;
            }
        }
        // Fused compare/subs/tst/lsrs + conditional branch, direct entry to Bcc,
        // and PC-relative ADD/SUB branch folding.
        {
            program fused;
            fused.init[0] = 0x00000003u;
            fused.init[1] = 0x80000001u;
            fused.init[2] = 0x00000005u;
            for (auto bits : {
                     0xea000002u, // b direct_bcc
                     0xe3500003u, // cmp r0, #3
                     0x0a000002u, // direct_bcc: beq skip1
                     0xe2822001u, // add r2, r2, #1
                     0xe2500001u, // subs r0, r0, #1
                     0x1afffffbu, // bne loop_back (back to cmp r0,#3)
                     0xe3110102u, // skip1: tst r1, #0x80000000 (rotated imm)
                     0x1a000001u, // bne skip2
                     0xe2822002u, // add r2, r2, #2
                     0xe1b030a0u, // skip2: lsrs r3, r0, #1
                     0x2a000001u, // bcs carry_set
                     0xe2822004u, // add r2, r2, #4
                     0xe3520000u, // carry_set: cmp r2, #0
                     0x128ff004u, // addne pc, pc, #4 (skip 2 insns)
                     0xe2822008u, // add r2, r2, #8
                     0xe2822010u, // add r2, r2, #16
                     0xe24ff004u, // sub pc, pc, #4 (self-branch? 8-4=+4 -> next insn)
                     0xe2822020u, // add r2, r2, #32
                     0xeafffffeu })
                push32(fused.code, bits);
            for (unsigned budget = 1; budget <= 20; ++budget) {
                fused.budget = budget;
                if (!run_pair("arm-fused-branches-pc-addsub", *dc, *da, fused, base_seed, true, cov, true))
                    ++failures;
            }
        }
        // Cross-page fall-through (page_end) and cross-page branch chaining.
        {
            program chain;
            chain.addr = (PROG_CODE_LO | 4095u) - 11; // 3 words before next 4 KiB page
            chain.init[0] = 0;
            for (auto bits : {
                     0xe2800001u, // +0: add r0, r0, #1
                     0xe2800002u, // +4: add r0, r0, #2
                     0xe2800004u, // +8: add r0, r0, #4 (last word of page -> fall through)
                     0xe2800008u, // next page +0: add r0, r0, #8
                     0xeafffffbu, // next page +4: b back to +0 (cross-page branch)
                     0xeafffffeu })
                push32(chain.code, bits);
            for (unsigned budget = 1; budget <= 16; ++budget) {
                chain.budget = budget;
                if (!run_pair("arm-cross-page-chain", *dc, *da, chain, base_seed, true, cov, true))
                    ++failures;
            }
        }
    }
    program memory_pairs;
    memory_pairs.thumb = true;
    memory_pairs.init[1] = PROG_DATA_PTR;
    memory_pairs.init[2] = 2;
    memory_pairs.init[13] = PROG_DATA_PTR;
    for (const auto pair : { 0x98000013u, 0x98009b01u, 0x00525a8bu, 0x90001850u }) {
        memory_pairs.code.clear();
        for (const auto hw : { 0x2300u, pair >> 16, pair & 65535u, 0xe7feu })
            push16(memory_pairs.code, hw);
        for (unsigned budget = 1; budget <= 4; ++budget) {
            memory_pairs.budget = budget;
            if (!run_pair("thumb-memory-pairs", *dc, *da, memory_pairs, base_seed, true, cov, true))
                ++failures;
        }
    }
    for (bool store : { false, true })
        for (bool retry : { false, true })
            for (bool writeback : { false, true })
                if (!check_thumb_memory_fault(store, retry, writeback, ekalynx))
                    ++failures;
    failures += check_thumb_counted_word_loop(*dc, *da, cov);
    failures += check_vfp_mac_cancellation(*dc, *da);
    failures += check_undefined_instructions(*dc);
    failures += check_breakpoint_resume(*dc);
    failures += check_block_link_invalidation(*dc);
    for (const suite_result &sr : results) {
        std::printf("  %s %s\n", sr.name, sr.failures ? "FAIL" : "ok");
        failures += sr.failures;
    }

    std::printf("  coverage: %llu programs, %llu dynarmic interpreter-fallback insts, "
                "%llu loop-accelerator attaches (%llu bulk iterations)\n",
        static_cast<unsigned long long>(cov.programs),
        static_cast<unsigned long long>(cov.fallback_insts),
        static_cast<unsigned long long>(cov.accel_attaches),
        static_cast<unsigned long long>(cov.accel_bulk_iterations));

    // Coverage assertions. Without these a suite that silently stopped
    // reaching its target would report a clean pass -- which is exactly how
    // the previous harness "verified" the loop accelerator it never ran.
    if (!ekalynx && cov.accel_attaches == 0) {
        std::printf("[HARNESS BUG] the loop accelerator never attached; the loop "
                    "suite is not testing it\n");
        failures++;
    }
    if (cov.fallback_insts != 0) {
        std::printf("[HARNESS BUG] dynarmic used its embedded interpreter for %llu "
                    "instruction(s); those cases were not independent\n",
            static_cast<unsigned long long>(cov.fallback_insts));
        failures++;
    }

    if (failures == 0) {
        std::printf("dyncom_difftest: PASS (%u single-instruction cases vs golden, "
                    "%llu programs vs dynarmic, VFP soft/host A/B, undefined-instruction "
                    "reporting, breakpoint resume, block-link invalidation, negative control)\n",
            count, static_cast<unsigned long long>(cov.programs));
        return 0;
    }
    std::printf("dyncom_difftest: FAIL (%u divergences)\n", failures);
    return 1;
}
