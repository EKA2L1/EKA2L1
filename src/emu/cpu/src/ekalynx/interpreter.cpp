// Copyright (c) 2026 EKA2L1 Team. Licensed under GPLv2 or later.
#include "decode.h"
#include "dsp.h"
#include "thumb.h"
#include "word_loop.h"
#include <atomic>
#include <bit>
#include <cpu/ekalynx.h>
#include <cpu/vfp.h>
#include <common/bytes.h>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#if defined(_MSC_VER)
#define EKALYNX_NOINLINE __declspec(noinline)
#elif defined(__GNUC__)
#define EKALYNX_NOINLINE [[gnu::noinline]]
#else
#define EKALYNX_NOINLINE
#endif

namespace eka2l1::arm {
    namespace {
        using namespace ekalynx;
        constexpr std::uint32_t N = 1u << 31, Z = 1u << 30, C = 1u << 29, V = 1u << 28, T = 1u << 5;

        constexpr bool test_condition(unsigned cond, std::uint32_t flags) {
            bool take;
            switch (cond >> 1) {
            case 0:
                take = flags & Z;
                break;
            case 1:
                take = flags & C;
                break;
            case 2:
                take = flags & N;
                break;
            case 3:
                take = flags & V;
                break;
            case 4:
                take = (flags & (C | Z)) == C;
                break;
            case 5:
                take = !((flags ^ (flags << 3)) & N);
                break;
            default:
                take = !(flags & Z) && !((flags ^ (flags << 3)) & N);
                break;
            }
            return take != static_cast<bool>(cond & 1);
        }

        bool passes(unsigned cond, std::uint32_t flags) {
            static constexpr auto masks = [] {
                std::array<std::uint16_t, 16> result {};
                for (unsigned cond = 0; cond < 16; ++cond)
                    for (unsigned nzcv = 0; nzcv < 16; ++nzcv)
                        result[cond] |= test_condition(cond, nzcv << 28) << nzcv;
                return result;
            }();
            return (masks[cond] >> (flags >> 28)) & 1;
        }

        std::uint32_t sub_nzcv(std::uint32_t a, std::uint32_t b, std::uint32_t& nzcv) {
#if defined(__aarch64__) && defined(__GNUC__)
            std::uint32_t r;
            std::uint64_t f;
            asm("subs %w[r], %w[a], %w[b]\n\tmrs %[f], nzcv"
                : [r] "=r"(r), [f] "=r"(f)
                : [a] "r"(a), [b] "r"(b)
                : "cc");
            nzcv = static_cast<std::uint32_t>(f);
            return r;
#else
            const auto r = a - b;
            nzcv = (r & N) | (r ? 0u : Z) | (a >= b ? C : 0u) | ((((a ^ b) & (a ^ r)) >> 31) ? V : 0u);
            return r;
#endif
        }

        std::uint32_t add_nzcv(std::uint32_t a, std::uint32_t b, std::uint32_t& nzcv) {
#if defined(__aarch64__) && defined(__GNUC__)
            std::uint32_t r;
            std::uint64_t f;
            asm("adds %w[r], %w[a], %w[b]\n\tmrs %[f], nzcv"
                : [r] "=r"(r), [f] "=r"(f)
                : [a] "r"(a), [b] "r"(b)
                : "cc");
            nzcv = static_cast<std::uint32_t>(f);
            return r;
#else
            const auto r = a + b;
            nzcv = (r & N) | (r ? 0u : Z) | (r < a ? C : 0u) | (((~(a ^ b) & (a ^ r)) >> 31) ? V : 0u);
            return r;
#endif
        }

        std::uint32_t cmp_nzcv(std::uint32_t a, std::uint32_t b) {
#if defined(__aarch64__) && defined(__GNUC__)
            std::uint64_t f;
            asm("cmp %w[a], %w[b]\n\tmrs %[f], nzcv"
                : [f] "=r"(f)
                : [a] "r"(a), [b] "r"(b)
                : "cc");
            return static_cast<std::uint32_t>(f);
#else
            std::uint32_t f;
            sub_nzcv(a, b, f);
            return f;
#endif
        }

        std::uint32_t cmn_nzcv(std::uint32_t a, std::uint32_t b) {
#if defined(__aarch64__) && defined(__GNUC__)
            std::uint64_t f;
            asm("cmn %w[a], %w[b]\n\tmrs %[f], nzcv"
                : [f] "=r"(f)
                : [a] "r"(a), [b] "r"(b)
                : "cc");
            return static_cast<std::uint32_t>(f);
#else
            std::uint32_t f;
            add_nzcv(a, b, f);
            return f;
#endif
        }

        std::uint32_t shift(std::uint32_t value, unsigned type, unsigned n, bool immediate, bool& carry) {
            if (!n && (!immediate || type == 0))
                return value;
            switch (type) {
            case 0:
                carry = n <= 32 && ((value >> (32 - n)) & 1);
                return n < 32 ? value << n : 0;
            case 1:
                if (!n)
                    n = 32;
                carry = n <= 32 && ((value >> (n - 1)) & 1);
                return n < 32 ? value >> n : 0;
            case 2:
                if (!n || n > 32)
                    n = 32;
                carry = (value >> (n - 1)) & 1;
                return static_cast<std::int32_t>(value) >> std::min(n, 31u);
            default:
                if (!n) {
                    const auto high = static_cast<std::uint32_t>(carry) << 31;
                    carry = value & 1;
                    return high | (value >> 1);
                }
                value = std::rotr(value, static_cast<int>(n));
                carry = value >> 31;
                return value;
            }
        }

        std::uint32_t data_processing(std::uint32_t bits, std::array<std::uint32_t, 16>& regs, std::uint32_t& flags,
            std::uint32_t pc, unsigned size) {
            const unsigned rn = bits >> 16 & 15, rd = bits >> 12 & 15, rm = bits & 15;
            auto reg = [&](unsigned index) { return index == 15 ? pc + 2 * size : regs[index]; };
            const unsigned kind = bits >> 21 & 15;
            bool carry = flags & C;
            const bool cin = carry;
            std::uint32_t rhs;
            if (bits & (1 << 25)) {
                const auto rotate = (bits >> 7) & 30;
                rhs = std::rotr(bits & 255u, static_cast<int>(rotate));
                if (rotate)
                    carry = rhs >> 31;
            } else {
                const bool immediate = !(bits & 16);
                const auto amount = immediate ? (bits >> 7 & 31) : (reg(bits >> 8 & 15) & 255);
                rhs = shift(reg(rm) + (!immediate && rm == 15 ? size : 0), bits >> 5 & 3, amount, immediate, carry);
            }
            auto lhs = reg(rn);
            if (size == 2 && rn == 15 && (bits & (1 << 25)))
                lhs &= ~3u;
            std::uint32_t result;
            bool overflow = flags & V;
            switch (kind) {
            case 0:
            case 8:
                result = lhs & rhs;
                break;
            case 1:
            case 9:
                result = lhs ^ rhs;
                break;
            case 12:
                result = lhs | rhs;
                break;
            case 13:
                result = rhs;
                break;
            case 14:
                result = lhs & ~rhs;
                break;
            case 15:
                result = ~rhs;
                break;
            default: {
                if (kind == 3 || kind == 7)
                    std::swap(lhs, rhs);
                const bool sub = kind == 2 || kind == 3 || kind == 6 || kind == 7 || kind == 10;
                if (sub)
                    rhs = ~rhs;
                const bool extra = kind >= 5 && kind <= 7 ? cin : sub;
                const auto sum = static_cast<std::uint64_t>(lhs) + rhs + extra;
                result = static_cast<std::uint32_t>(sum);
                carry = sum >> 32;
                overflow = (~(lhs ^ rhs) & (lhs ^ result)) >> 31;
                break;
            }
            }
            if (bits & (1 << 20)) {
                flags = (flags & ~(N | Z)) | (result & N) | (result ? 0 : Z);
                flags = (flags & ~(C | V)) | (carry ? C : 0) | (overflow ? V : 0);
            }
            if (kind < 8 || kind > 11) {
                if (rd == 15)
                    return result & ~(size - 1);
                regs[rd] = result;
            }
            return pc + size;
        }

        void convert_integer_to_double(std::array<std::uint32_t, 64>& bank, unsigned dst, unsigned src, bool sign) {
            // Every 32-bit integer is exactly representable in binary64.
            const double value = sign ? double(static_cast<std::int32_t>(bank[src])) : double(bank[src]);
            const auto pair = std::bit_cast<std::uint64_t>(value);
            bank[dst] = static_cast<std::uint32_t>(pair);
            bank[dst + 1] = static_cast<std::uint32_t>(pair >> 32);
        }

        template <bool store> void transfer_low_registers(std::uint8_t* memory, std::uint32_t* regs, unsigned count) {
            const auto copy = [&]<unsigned words>() {
                if constexpr (store)
                    std::memcpy(memory, regs, words * 4);
                else
                    std::memcpy(regs, memory, words * 4);
            };
            switch (count) {
            case 1: copy.template operator()<1>(); break;
            case 2: copy.template operator()<2>(); break;
            case 3: copy.template operator()<3>(); break;
            case 4: copy.template operator()<4>(); break;
            case 5: copy.template operator()<5>(); break;
            case 6: copy.template operator()<6>(); break;
            case 7: copy.template operator()<7>(); break;
            case 8: copy.template operator()<8>(); break;
            }
        }

        class interpreter final : public core {
            struct alignas(16) fast_tlb_entry {
                std::uint32_t tag { 0xFFFFFFFFu };
                std::uintptr_t host_delta {};
            };
            static_assert(sizeof(fast_tlb_entry) == 16);
            struct code_page {
                std::uint64_t key;
                std::unique_ptr<instruction[]> entries;
                std::unique_ptr<arm_op[]> arm_ops;
                std::vector<word_loop> loops;
                std::unique_ptr<thumb::op[]> thumb_ops;
            };
            std::unordered_map<std::uint64_t, code_page> pages_;
            std::array<code_page*, 512> recent_ {};
            thread_context state_ {};
            std::array<fast_tlb_entry, 512> read_tlb_ {};
            std::array<fast_tlb_entry, 512> write_tlb_ {};
            std::array<fast_tlb_entry, 512> exec_tlb_ {};
            exclusive_monitor* monitor_;
            std::uint32_t asid_ {}, retired_ {};
            bool tagged_ {};
            std::atomic<bool> stopped_ {};

            std::uint8_t* tlb_ptr(address addr, unsigned size, bool write) const {
                const auto& entry = (write ? write_tlb_ : read_tlb_)[(addr >> 12) & 511u];
                if (entry.tag != (addr & ~4095u))
                    return nullptr;
                if (size != 1 && (addr & 4095u) > 4096u - size)
                    return nullptr;
                return reinterpret_cast<std::uint8_t*>(entry.host_delta + addr);
            }

            void exchange(std::uint32_t target) {
                const bool thumb = target & 1;
                state_.cpsr = (state_.cpsr & ~T) | (thumb ? T : 0);
                state_.set_pc(target & (thumb ? ~1u : ~3u));
            }

            template <typename U, typename Callback>
            U access(address addr, U value, Callback& callback, bool write, bool code = false) {
                const auto& entry = (code ? exec_tlb_ : write ? write_tlb_ : read_tlb_)[(addr >> 12) & 511u];
                const auto offset = addr & 4095u;
                if (entry.tag == (addr & ~4095u) && (sizeof(U) == 1 || offset <= 4096u - sizeof(U))) {
                    auto* ptr = reinterpret_cast<std::uint8_t*>(entry.host_delta + addr);
                    if (write)
                        std::memcpy(ptr, &value, sizeof(U));
                    else
                        std::memcpy(&value, ptr, sizeof(U));
                } else if (!callback(addr, &value)
                    && exception_handler(
                        write ? exception_type_access_violation_write : exception_type_access_violation_read, addr)) {
                    callback(addr, &value);
                }
                return value;
            }

            template <typename U> U data_order(U value) const {
                if constexpr (sizeof(U) == 1)
                    return value;
                else
                    return state_.cpsr & 0x200 ? common::byte_swap(value) : value;
            }

            template <typename U> U memory(address addr, bool load, U value = 0) {
                if (load)
                    value = 0;
                if constexpr (sizeof(U) == 1) {
                    return access(addr, value, load ? read_8bit : write_8bit, !load);
                } else {
                    if (!load)
                        value = data_order(value);
                    if constexpr (sizeof(U) == 2)
                        value = access(addr, value, load ? read_16bit : write_16bit, !load);
                    else
                        value = access(addr, value, load ? read_32bit : write_32bit, !load);
                    return load ? data_order(value) : value;
                }
            }

            template <typename U, typename Read, typename CompareExchange>
            bool swap_memory(address addr, U value, std::uint32_t& result, Read& read, CompareExchange& compare_exchange) {
                U previous;
                bool retried_fault = false;
                for (;;) {
                    if (!read(addr, &previous)) {
                        if (!exception_handler(exception_type_access_violation_read, addr) || !read(addr, &previous))
                            return false;
                    }
                    const auto status = compare_exchange(addr, data_order(value), previous);
                    if (status > 0) {
                        result = data_order(previous);
                        return true;
                    }
                    if (status < 0) {
                        if (retried_fault || !exception_handler(exception_type_access_violation_write, addr))
                            return false;
                        retried_fault = true;
                    }
                    if (stopped_)
                        return false;
                }
            }

            unsigned page_slot(std::uint32_t page, bool thumb) const {
                return ((page * 0x9e3779b9u) >> 23) ^ ((asid_ * 31u + thumb) & 511);
            }

            code_page& lookup_page(std::uint32_t page, bool thumb) {
                const auto key = (std::uint64_t(asid_) << 21) | (page << 1) | unsigned(thumb);
                auto& recent = recent_[page_slot(page, thumb)];
                if (recent && recent->key == key)
                    return *recent;
                auto found = pages_.find(key);
                if (found == pages_.end()) {
                    if (pages_.size() == 512) {
                        recent_.fill(nullptr);
                        pages_.clear();
                    }
                    found = pages_.try_emplace(key).first;
                    found->second.key = key;
                }
                recent = &found->second;
                return *recent;
            }

            instruction fetch(address pc, bool thumb) {
                const auto page = pc >> 12;
                const auto index = (pc & 4095) >> (thumb ? 1 : 2);
                auto& cached = lookup_page(page, thumb);
                if (cached.entries && cached.entries[index].op != opcode::empty)
                    return cached.entries[index];
                const auto word = access(pc & ~3u, 0u, read_code, false, true);
                const auto op = decode(thumb && (pc & 2) ? word >> 16 : word, thumb);
                auto& dest = lookup_page(page, thumb);
                if (!dest.entries)
                    dest.entries = std::make_unique<instruction[]>(thumb ? 2048 : 1024);
                dest.entries[index] = op;
                return op;
            }

            void execute_vfp_arithmetic(std::uint32_t bits) {
                vfp_register_view view { state_.fpu_registers };
                const auto exceptions = bits & (1u << 8) ? vfp_double_cpdo(&view, bits, state_.fpscr)
                                                         : vfp_single_cpdo(&view, bits, state_.fpscr, true);
                if (exceptions)
                    state_.fpscr = vfp_apply_exceptions(exceptions, bits, state_.fpscr);
            }

            arm_op* decode_arm_page_table(code_page& slot, address base, const void* const* handlers);
            thumb::op* decode_thumb_page_table(code_page& slot, address base);
            EKALYNX_NOINLINE static std::uint32_t run_arm_data_slow(std::uint32_t bits,
                std::array<std::uint32_t, 16>& regs, std::uint32_t& cpsr, std::uint32_t pc);
            EKALYNX_NOINLINE static void run_arm_dual_multiply_slow(std::uint32_t bits,
                std::array<std::uint32_t, 16>& regs, std::uint32_t& cpsr);
            EKALYNX_NOINLINE unsigned run_word_loop_slow(const word_loop& loop,
                std::array<std::uint32_t, 16>& regs, unsigned budget);
            EKALYNX_NOINLINE bool execute_word_loop_first_slow(const arm_op& op,
                std::array<std::uint32_t, 16>& regs);
            void run_arm_page(std::uint32_t budget);
            void run_thumb_page(std::uint32_t budget);

            void execute(instruction op, std::uint32_t pc, unsigned size);

        public:
            explicit interpreter(exclusive_monitor* monitor)
                : monitor_(monitor) {
                state_.cpsr = 0x10;
                state_.set_sp(0x10000000);
            }
            void run(std::uint32_t budget) override {
                stopped_ = false;
                retired_ = 0;
                while (!stopped_ && retired_ < budget) {
                    const bool thumb = state_.cpsr & T;
                    const auto pc = state_.get_pc() & (thumb ? ~1u : ~3u);
                    state_.set_pc(pc);
                    if (!(state_.cpsr & 0x200)) {
                        const auto before = retired_;
                        const auto limit = before + std::min(budget - before, 4096u);
                        if (thumb)
                            run_thumb_page(limit);
                        else
                            run_arm_page(limit);
                        if (retired_ != before || stopped_)
                            continue;
                    }
                    auto op = fetch(pc, thumb);
                    if (stopped_)
                        break;
                    ++retired_;
                    if (op.condition < 14 && !passes(op.condition, state_.cpsr))
                        state_.set_pc(pc + (thumb ? 2 : 4));
                    else
                        execute(op, pc, thumb ? 2 : 4);
                }
            }
            void stop() override { stopped_ = true; }
            void step() override { run(1); }
            void save_context(thread_context& ctx) override { ctx = state_; }
            void load_context(const thread_context& ctx) override {
                state_ = ctx;
                if (!tagged_)
                    clear_instruction_cache();
            }
            void set_asid(std::uint32_t asid) override {
                asid_ = asid;
                tagged_ = true;
            }
            void clear_instruction_cache() override {
                recent_.fill(nullptr);
                pages_.clear();
            }
            void imb_range(address, std::size_t) override { clear_instruction_cache(); }
            void flush_tlb() override {
                read_tlb_.fill({});
                write_tlb_.fill({});
                exec_tlb_.fill({});
            }
            void set_tlb_page(address addr, std::uint8_t* ptr, prot perm) override {
                const auto page = addr & ~4095u;
                const auto slot = (addr >> 12) & 511u;
                const auto delta = reinterpret_cast<std::uintptr_t>(ptr) - addr;
                read_tlb_[slot] = (perm & prot_read) ? fast_tlb_entry { page, delta } : fast_tlb_entry {};
                write_tlb_[slot] = (perm & prot_write) ? fast_tlb_entry { page, delta } : fast_tlb_entry {};
                exec_tlb_[slot] = (perm & prot_exec) ? fast_tlb_entry { page, delta } : fast_tlb_entry {};
            }
            void dirty_tlb_page(address addr) override {
                const auto page = addr & ~4095u;
                const auto slot = (addr >> 12) & 511u;
                if (read_tlb_[slot].tag == page)
                    read_tlb_[slot] = {};
                if (write_tlb_[slot].tag == page)
                    write_tlb_[slot] = {};
                if (exec_tlb_[slot].tag == page)
                    exec_tlb_[slot] = {};
            }
            bool should_clear_old_memory_map() const override { return false; }
            std::uint32_t get_num_instruction_executed() override { return retired_; }
            std::uint32_t get_pc() override { return get_reg(15); }
            std::uint32_t get_lr() override { return get_reg(14); }
            std::uint32_t get_sp() override { return get_reg(13); }
            void set_pc(std::uint32_t v) override { set_reg(15, v); }
            void set_lr(std::uint32_t v) override { set_reg(14, v); }
            void set_sp(std::uint32_t v) override { set_reg(13, v); }
            bool is_thumb_mode() override { return get_cpsr() & T; }
            std::uint32_t get_reg(std::size_t i) override { return state_.cpu_registers[i]; }
            void set_reg(std::size_t i, std::uint32_t v) override { state_.cpu_registers[i] = v; }
            std::uint32_t get_cpsr() override { return state_.cpsr; }
            void set_cpsr(std::uint32_t v) override { state_.cpsr = v; }
            std::uint32_t get_fpscr() override { return state_.fpscr; }
            void set_fpscr(std::uint32_t v) override { state_.fpscr = v; }
            std::uint32_t get_vfp(std::size_t i) override { return state_.fpu_registers[i]; }
            void set_vfp(std::size_t i, std::uint32_t v) override { state_.fpu_registers[i] = v; }
        };

        EKALYNX_NOINLINE arm_op* interpreter::decode_arm_page_table(code_page& slot, address base,
            [[maybe_unused]] const void* const* handlers) {
            const auto& entry = exec_tlb_[(base >> 12) & 511u];
            if (entry.tag != base)
                return nullptr;
            const auto* code = reinterpret_cast<const std::uint8_t*>(entry.host_delta + base);
            slot.arm_ops = std::make_unique_for_overwrite<arm_op[]>(1025);
            for (unsigned i = 0; i < 1024; ++i) {
                std::uint32_t bits;
                std::memcpy(&bits, code + 4 * i, 4);
                slot.arm_ops[i] = decode_arm_page(bits);
                const auto branch = slot.arm_ops[i];
                if (branch.code == arm_code::branch && branch.value > 0u - word_loop::capacity
                    && i >= 0u - branch.value) {
                    const auto loop_start = i + branch.value;
                    if (auto loop = analyze_word_loop(slot.arm_ops.get() + loop_start, 1 - branch.value)) {
                        slot.arm_ops[loop_start].code = arm_code::word_loop_entry;
                        slot.arm_ops[loop_start].cond = 14;
                        slot.arm_ops[loop_start].value = static_cast<unsigned>(slot.loops.size());
                        slot.loops.push_back(*loop);
                    }
                }
            }
            for (unsigned i = 1; i < 1024; ++i)
                fuse_arm(slot.arm_ops[i - 1], slot.arm_ops[i]);
            for (unsigned i = 0; i + 2 < 1024; ++i)
                fuse_arm_block(slot.arm_ops.get() + i, 1024 - i);
            slot.arm_ops[1024] = { .code = arm_code::page_end, .cond = 14 };
            // Pre-resolve page-local targets/PCs and wrap predicated ops for branchless dispatch.
            for (unsigned i = 0; i < 1024; ++i) {
                auto& op = slot.arm_ops[i];
                const auto pc = base + 4u * i;
                switch (op.code) {
                case arm_code::branch:
                    op.aux = i + op.value;
                    break;
                case arm_code::call:
                    op.aux = i + op.value;
                    op.value = pc + 4u;
                    break;
                case arm_code::blx:
                    op.value = pc + 4u;
                    break;
                case arm_code::ldr_lit:
                case arm_code::ldr_pc_literal:
                    op.value = pc + op.value;
                    break;
                case arm_code::ldr_pc_table:
                    op.value = pc + 8u;
                    break;
                case arm_code::cmp_branch:
                case arm_code::cmp_i_branch:
                case arm_code::subs_i_branch:
                case arm_code::tst_i_branch:
                case arm_code::lsrs_branch:
                    op.aux = (i + 1u) + op.aux;
                    break;
                default:
                    break;
                }
#if defined(__GNUC__)
                const auto real_h = handlers[static_cast<unsigned>(op.code)];
                if (op.cond < 14) {
                    op.real_handler = real_h;
                    op.handler = handlers[static_cast<unsigned>(arm_code::cond_check)];
                    op.code = arm_code::cond_check;
                } else {
                    op.handler = real_h;
                }
#else
                if (op.cond < 14) {
                    op.real_code = op.code;
                    op.code = arm_code::cond_check;
                }
#endif
            }
#if defined(__GNUC__)
            slot.arm_ops[1024].handler = handlers[static_cast<unsigned>(arm_code::page_end)];
#endif
            return slot.arm_ops.get();
        }

        EKALYNX_NOINLINE thumb::op* interpreter::decode_thumb_page_table(code_page& slot, address base) {
            const auto& entry = exec_tlb_[(base >> 12) & 511u];
            if (entry.tag != base)
                return nullptr;
            const auto* code = reinterpret_cast<const std::uint8_t*>(entry.host_delta + base);
            slot.thumb_ops = std::make_unique_for_overwrite<thumb::op[]>(2049);
            for (unsigned i = 0; i < 2048; ++i) {
                std::uint16_t bits;
                std::memcpy(&bits, code + 2 * i, sizeof(bits));
                slot.thumb_ops[i] = thumb::decode(bits);
                if (i)
                    thumb::fuse(slot.thumb_ops[i - 1], slot.thumb_ops[i]);
            }
            slot.thumb_ops[2048] = { thumb::code::other, 0, 0, 0 };
            return slot.thumb_ops.get();
        }

        EKALYNX_NOINLINE std::uint32_t interpreter::run_arm_data_slow(std::uint32_t bits,
            std::array<std::uint32_t, 16>& regs, std::uint32_t& cpsr, std::uint32_t pc) {
            return data_processing(bits, regs, cpsr, pc, 4);
        }

        EKALYNX_NOINLINE void interpreter::run_arm_dual_multiply_slow(std::uint32_t bits,
            std::array<std::uint32_t, 16>& regs, std::uint32_t& cpsr) {
            ekalynx::dual_multiply(bits, regs, cpsr);
        }

        EKALYNX_NOINLINE unsigned interpreter::run_word_loop_slow(const word_loop& loop,
            std::array<std::uint32_t, 16>& regs, unsigned budget) {
            return run_word_loop(loop, regs, budget, [this](unsigned addr, unsigned size, bool write) {
                return tlb_ptr(addr, size, write);
            });
        }

        EKALYNX_NOINLINE bool interpreter::execute_word_loop_first_slow(const arm_op& op,
            std::array<std::uint32_t, 16>& regs) {
            using enum arm_code;
            const auto a = regs[op.a];
            auto& d = regs[op.d];
            switch (op.code) {
            case add_i:
                d = a + op.value;
                return true;
            case sub_i:
                d = a - op.value;
                return true;
            case mov_i:
                d = op.value;
                return true;
            case mov_lsl:
                d = regs[op.b] << op.shift;
                return true;
            case add_lsl:
                d = a + (regs[op.b] << op.shift);
                return true;
            case ldr: {
                auto* p = tlb_ptr(a + op.value, 4, false);
                if (!p)
                    return false;
                std::memcpy(&d, p, 4);
                return true;
            }
            case str: {
                auto* p = tlb_ptr(a + op.value, 4, true);
                if (!p)
                    return false;
                std::memcpy(p, &d, 4);
                return true;
            }
            case str_index: {
                const auto updated = a + (regs[op.b] << op.shift);
                auto* p = tlb_ptr(updated, 4, true);
                if (!p)
                    return false;
                std::memcpy(p, &d, 4);
                if (op.flags)
                    regs[op.a] = updated;
                return true;
            }
            case ldm:
            case stm: {
                const bool store = op.code == stm;
                auto* p = tlb_ptr(a + static_cast<std::int8_t>(op.flags), 4u * op.shift, store);
                if (!p)
                    return false;
                for (auto mask = op.value; mask; mask &= mask - 1, p += 4) {
                    auto& r = regs[std::countr_zero(mask)];
                    if (store)
                        std::memcpy(p, &r, 4);
                    else
                        std::memcpy(&r, p, 4);
                }
                return true;
            }
            default:
                return false;
            }
        }

        void interpreter::run_arm_page(std::uint32_t budget) {
#if defined(__GNUC__)
#define EKALYNX_HANDLER_ADDRESS(name) &&handle_##name,
            static const void* const handlers[] = { EKALYNX_ARM_CODES(EKALYNX_HANDLER_ADDRESS) };
#undef EKALYNX_HANDLER_ADDRESS
#else
            constexpr const void* const* handlers = nullptr;
#endif
            const auto start = state_.get_pc();
            auto base = start & ~4095u;
            auto* slot = &lookup_page(base >> 12, false);
            auto* ops = slot->arm_ops.get();
            if (!ops) {
                ops = decode_arm_page_table(*slot, base, handlers);
                if (!ops)
                    return;
            }
            auto& regs = state_.cpu_registers;
            const arm_op* ip = ops + ((start & 4095u) >> 2);
            auto remaining = budget - retired_;
            // Keep NZCV separate from low CPSR bits and never take either's address.
            std::uint32_t nzcv = state_.cpsr & 0xf0000000u;
            std::uint32_t cpsr_low = state_.cpsr & 0x0fffffffu;
            std::uint32_t target = 0;

            auto ptr = [&]<bool Write, unsigned Size>(std::uint32_t addr) -> std::uint8_t* {
                const auto& entry = (Write ? write_tlb_ : read_tlb_)[(addr >> 12) & 511u];
                if (entry.tag != (addr & ~4095u))
                    return nullptr;
                if constexpr (Size != 1) {
                    if ((addr & 4095u) > 4096u - Size)
                        return nullptr;
                }
                return reinterpret_cast<std::uint8_t*>(entry.host_delta + addr);
            };
            auto ptr_dyn = [&](std::uint32_t addr, unsigned size, bool write) -> std::uint8_t* {
                const auto& entry = (write ? write_tlb_ : read_tlb_)[(addr >> 12) & 511u];
                if (entry.tag != (addr & ~4095u) || (size != 1 && (addr & 4095u) > 4096u - size))
                    return nullptr;
                return reinterpret_cast<std::uint8_t*>(entry.host_delta + addr);
            };
            auto transfer = [&]<bool Write, bool Byte>(std::uint32_t addr, std::uint32_t& value) {
                auto* p = ptr.template operator()<Write, Byte ? 1u : 4u>(addr);
                if (!p)
                    return false;
                if constexpr (Write && Byte)
                    *p = static_cast<std::uint8_t>(value);
                else if constexpr (Write)
                    std::memcpy(p, &value, 4);
                else if constexpr (Byte)
                    value = *p;
                else
                    std::memcpy(&value, p, 4);
                return true;
            };
            const auto halfword = [&]<arm_code Code>(const arm_op& op) {
                using enum arm_code;
                constexpr bool indexed = Code == ldrh_index || Code == strh_index || Code == ldrsh_index
                    || Code == ldrsb_index;
                constexpr bool store = Code == strh || Code == strh_index;
                constexpr unsigned size = Code == ldrsb_index ? 1u : 2u;
                const auto address = regs[op.a];
                const auto updated = address + (indexed ? regs[op.b] : op.value);
                auto* p = ptr.template operator()<store, size>(!indexed && op.flags ? address : updated);
                if (!p)
                    return false;
                auto& dest = regs[op.d];
                if constexpr (store) {
                    const auto value = static_cast<std::uint16_t>(dest);
                    std::memcpy(p, &value, sizeof(value));
                } else if constexpr (Code == ldrsb_index) {
                    dest = static_cast<std::uint32_t>(static_cast<std::int8_t>(*p));
                } else {
                    std::uint16_t value;
                    std::memcpy(&value, p, sizeof(value));
                    dest = (Code == ldrsh || Code == ldrsh_index) ? static_cast<std::int16_t>(value) : value;
                }
                if (!indexed && op.flags)
                    regs[op.a] = updated;
                return true;
            };
            const auto multiply_long = [&](const arm_op& op) {
                const auto left = static_cast<std::int32_t>(regs[op.b]);
                const auto right = static_cast<std::int32_t>(regs[op.value]);
                const auto product = static_cast<std::uint64_t>(std::int64_t(left) * right);
                regs[op.d] = static_cast<std::uint32_t>(product);
                regs[op.a] = static_cast<std::uint32_t>(product >> 32);
            };
            const auto arithmetic = [&]<arm_code Code>(const arm_op& op) {
                using enum arm_code;
                auto& dest = regs[op.d];
                if constexpr (Code == add_i)
                    dest = regs[op.a] + op.value;
                else if constexpr (Code == add_lsl)
                    dest = regs[op.a] + (regs[op.b] << op.shift);
                else if constexpr (Code == orr_lsl)
                    dest = regs[op.a] | (regs[op.b] << op.shift);
                else if constexpr (Code == mov_lsl)
                    dest = regs[op.b] << op.shift;
                else {
                    static_assert(Code == smull);
                    multiply_long(op);
                }
            };
            const auto run_block = [&]<arm_code First, arm_code... Rest>() {
                using enum arm_code;
                unsigned completed = 0;
                const auto step = [&]<arm_code Code>() {
                    const auto& op = ip[completed];
                    if constexpr (Code == ldrh_index || Code == strh_index || Code == strh) {
                        if (!halfword.template operator()<Code>(op))
                            return false;
                    } else if constexpr (Code == data) {
                        std::uint32_t tmp = cpsr_low | nzcv;
                        run_arm_data_slow(op.value, regs, tmp, base + 4u * static_cast<unsigned>((ip + completed) - ops));
                        nzcv = tmp & 0xf0000000u;
                        cpsr_low = tmp & 0x0fffffffu;
                    } else {
                        arithmetic.template operator()<Code>(op);
                    }
                    ++completed;
                    return true;
                };
                // Leave PC and the budget at the first instruction needing the slow path.
                const bool success = step.template operator()<First>()
                    && (remaining < 1 + sizeof...(Rest) || (step.template operator()<Rest>() && ...));
                const auto skipped = success ? completed - 1 : completed;
                ip += skipped;
                remaining -= skipped;
                return success;
            };

            const auto run_vfp_mem = [&]<bool Store>() {
                const auto pc = base + 4u * static_cast<unsigned>(ip - ops);
                const auto address = ip->a == 15 ? pc + 8u : regs[ip->a];
                const auto updated = address + ip->value;
                const auto bytes = 4u * ip->shift;
                auto* memory = ptr_dyn(ip->flags & 1 ? address : updated, bytes, Store);
                if (!memory)
                    return false;
                auto* words = state_.fpu_registers.data() + ip->b;
                if constexpr (Store)
                    std::memcpy(memory, words, bytes);
                else
                    std::memcpy(words, memory, bytes);
                if (ip->flags & 2)
                    regs[ip->a] = updated;
                return true;
            };
            const auto run_multiple = [&]<bool Store>() {
                const auto a = regs[ip->a];
                auto* p = ptr_dyn(a + static_cast<std::int8_t>(ip->flags), 4u * ip->shift, Store);
                if (!p)
                    return false;
                if constexpr (Store) {
                    if (ip->value & 0x8000u)
                        regs[15] = base + 4u * static_cast<unsigned>(ip - ops) + 8u;
                }
                for (auto mask = ip->value; mask; mask &= mask - 1, p += 4) {
                    auto& r = regs[std::countr_zero(mask)];
                    if constexpr (Store)
                        std::memcpy(p, &r, 4);
                    else
                        std::memcpy(&r, p, 4);
                }
                if (ip->b)
                    regs[ip->a] = a + static_cast<std::int8_t>(ip->b);
                return true;
            };

            if (!remaining) [[unlikely]]
                goto done_at_ip;

            {
                using enum arm_code;
#if defined(__GNUC__)
#define EKALYNX_JUMP(target_h)                              \
    do {                                                    \
        const void* _h = (target_h);                        \
        asm volatile("" : "+r"(_h) : "i"(__COUNTER__));     \
        goto *_h;                                           \
    } while (0)
#define EKALYNX_DISPATCH() EKALYNX_JUMP(ip->handler)
#define EKALYNX_NEXT()                                      \
    do {                                                    \
        const void* _h = (++ip)->handler;                   \
        if (!--remaining) [[unlikely]]                      \
            goto done_at_ip;                                \
        asm volatile("" : "+r"(_h) : "i"(__COUNTER__));     \
        goto *_h;                                           \
    } while (0)
#define EKALYNX_CASE(name) handle_##name:
#else
                arm_code code = ip->code;
#define EKALYNX_DISPATCH()          \
    do {                            \
        code = ip->code;            \
        goto dispatch_switch;       \
    } while (0)
#define EKALYNX_NEXT()                                \
    do {                                              \
        ++ip;                                         \
        if (!--remaining) [[unlikely]]                \
            goto done_at_ip;                          \
        EKALYNX_DISPATCH();                           \
    } while (0)
#define EKALYNX_CASE(name) case arm_code::name:
#endif
#define EKALYNX_BRANCH_IDX(target_idx)                                         \
    do {                                                                       \
        const auto next_idx = (target_idx);                                    \
        if (next_idx < 1024u) {                                                \
            ip = ops + next_idx;                                               \
            if (!remaining) [[unlikely]]                                       \
                goto done_at_ip;                                               \
            EKALYNX_DISPATCH();                                                \
        }                                                                      \
        target = base + 4u * next_idx;                                         \
        goto chain_arm_target;                                                 \
    } while (0)
#define EKALYNX_BRANCH_ABS(dst)                                                \
    do {                                                                       \
        target = (dst);                                                        \
        if (target & 1u) {                                                     \
            retired_ = budget - remaining;                                     \
            state_.cpsr = (cpsr_low | nzcv) | T;                               \
            state_.set_pc(target & ~1u);                                       \
            return;                                                            \
        }                                                                      \
        const auto next_idx = (target - base) >> 2;                            \
        if (next_idx < 1024u) {                                                \
            ip = ops + next_idx;                                               \
            if (!remaining) [[unlikely]]                                       \
                goto done_at_ip;                                               \
            EKALYNX_DISPATCH();                                                \
        }                                                                      \
        goto chain_arm_target;                                                 \
    } while (0)

                EKALYNX_DISPATCH();
#if !defined(__GNUC__)
            dispatch_switch:
#endif
                switch (
#if defined(__GNUC__)
                    ip->code
#else
                    code
#endif
                ) {
#define EKALYNX_RUN_ARM_BLOCK(_, name, ...)                  \
    EKALYNX_CASE(name)                                       \
        if (!run_block.template operator()<__VA_ARGS__>())   \
            goto done_at_ip;                                 \
        EKALYNX_NEXT();
                EKALYNX_ARM_BLOCKS(EKALYNX_RUN_ARM_BLOCK, _)
#undef EKALYNX_RUN_ARM_BLOCK
                EKALYNX_CASE(cond_check)
                    if (!passes(ip->cond, nzcv))
                        EKALYNX_NEXT();
#if defined(__GNUC__)
                    EKALYNX_JUMP(ip->real_handler);
#else
                    code = ip->real_code;
                    goto dispatch_switch;
#endif
                EKALYNX_CASE(data) {
                    const auto pc = base + 4u * static_cast<unsigned>(ip - ops);
                    std::uint32_t tmp = cpsr_low | nzcv;
                    const auto next = run_arm_data_slow(ip->value, regs, tmp, pc);
                    nzcv = tmp & 0xf0000000u;
                    cpsr_low = tmp & 0x0fffffffu;
                    if (next == pc + 4u)
                        EKALYNX_NEXT();
                    --remaining;
                    target = next;
                    const auto next_idx = (target - base) >> 2;
                    if (next_idx < 1024u) {
                        ip = ops + next_idx;
                        if (!remaining) [[unlikely]]
                            goto done_at_ip;
                        EKALYNX_DISPATCH();
                    }
                    goto chain_arm_target;
                }
                EKALYNX_CASE(vfp_load)
                    if (!run_vfp_mem.template operator()<false>())
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(vfp_store)
                    if (!run_vfp_mem.template operator()<true>())
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(hint)
                    EKALYNX_NEXT();
                EKALYNX_CASE(dual_multiply) {
                    std::uint32_t tmp = cpsr_low | nzcv;
                    run_arm_dual_multiply_slow(ip->value, regs, tmp);
                    nzcv = tmp & 0xf0000000u;
                    cpsr_low = tmp & 0x0fffffffu;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(vfp_math)
                    execute_vfp_arithmetic(ip->value);
                    EKALYNX_NEXT();
                EKALYNX_CASE(write_flags) {
                    const auto mask = ip->value;
                    const auto v = regs[ip->b] & mask;
                    nzcv = (nzcv & ~mask) | (v & 0xf0000000u);
                    cpsr_low = (cpsr_low & ~mask) | (v & 0x0fffffffu);
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(vmov_from)
                    regs[ip->d] = state_.fpu_registers[ip->value];
                    EKALYNX_NEXT();
                EKALYNX_CASE(vmov_to)
                    state_.fpu_registers[ip->value] = regs[ip->d];
                    EKALYNX_NEXT();
                EKALYNX_CASE(vmov_pair_from)
                    regs[ip->d] = state_.fpu_registers[ip->value];
                    regs[ip->a] = state_.fpu_registers[ip->value + 1];
                    EKALYNX_NEXT();
                EKALYNX_CASE(vmov_pair_to)
                    state_.fpu_registers[ip->value] = regs[ip->d];
                    state_.fpu_registers[ip->value + 1] = regs[ip->a];
                    EKALYNX_NEXT();
                EKALYNX_CASE(widen_integer)
                    convert_integer_to_double(state_.fpu_registers, ip->value, ip->b, ip->flags);
                    EKALYNX_NEXT();
                EKALYNX_CASE(page_end)
                    target = base + 4096u;
                    goto chain_arm_target;
                EKALYNX_CASE(word_loop_entry) {
                    const auto& loop = slot->loops[ip->value];
                    if (const auto iterations = run_word_loop_slow(loop, regs, remaining)) {
                        const auto left = regs[loop.reverse_compare ? loop.limit : loop.counter];
                        const auto right = regs[loop.reverse_compare ? loop.counter : loop.limit];
                        nzcv = cmp_nzcv(left, right);
                        remaining -= iterations * loop.length;
                        if (regs[loop.counter] == regs[loop.limit])
                            ip += loop.length;
                        if (!remaining) [[unlikely]]
                            goto done_at_ip;
                        EKALYNX_DISPATCH();
                    }
                    if (!execute_word_loop_first_slow(loop.body[0], regs))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(other) {
                    const auto pc = base + 4u * static_cast<unsigned>(ip - ops);
                    retired_ = budget - remaining + 1u;
                    state_.cpsr = cpsr_low | nzcv;
                    state_.set_pc(pc);
                    execute({ ip->value, ip->generic, ip->cond }, pc, 4);
                    return;
                }
                EKALYNX_CASE(add_i)
                    regs[ip->d] = regs[ip->a] + ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(add_lsl)
                    regs[ip->d] = regs[ip->a] + (regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(add_lsr)
                    regs[ip->d] = regs[ip->a] + (regs[ip->b] >> ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(add_asr)
                    regs[ip->d] = regs[ip->a] + static_cast<std::uint32_t>(static_cast<std::int32_t>(regs[ip->b]) >> ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(adds_i)
                    regs[ip->d] = add_nzcv(regs[ip->a], ip->value, nzcv);
                    EKALYNX_NEXT();
                EKALYNX_CASE(adds_r)
                    regs[ip->d] = add_nzcv(regs[ip->a], regs[ip->b], nzcv);
                    EKALYNX_NEXT();
                EKALYNX_CASE(sub_i)
                    regs[ip->d] = regs[ip->a] - ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(subs_r)
                    regs[ip->d] = sub_nzcv(regs[ip->a], regs[ip->b], nzcv);
                    EKALYNX_NEXT();
                EKALYNX_CASE(sub_lsl)
                    regs[ip->d] = regs[ip->a] - (regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(rsb_i)
                    regs[ip->d] = ip->value - regs[ip->a];
                    EKALYNX_NEXT();
                EKALYNX_CASE(rsb_lsl)
                    regs[ip->d] = (regs[ip->b] << ip->shift) - regs[ip->a];
                    EKALYNX_NEXT();
                EKALYNX_CASE(mul)
                    regs[ip->d] = regs[ip->a] * regs[ip->b];
                    EKALYNX_NEXT();
                EKALYNX_CASE(mla)
                    regs[ip->d] = regs[ip->a] * regs[ip->b] + regs[ip->value];
                    EKALYNX_NEXT();
                EKALYNX_CASE(smull)
                    multiply_long(*ip);
                    EKALYNX_NEXT();
                EKALYNX_CASE(adc_r)
                    regs[ip->d] = regs[ip->a] + regs[ip->b] + ((nzcv >> 29) & 1u);
                    EKALYNX_NEXT();
                EKALYNX_CASE(and_lsl)
                    regs[ip->d] = regs[ip->a] & (regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(and_lsr)
                    regs[ip->d] = regs[ip->a] & (regs[ip->b] >> ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(orr_i)
                    regs[ip->d] = regs[ip->a] | ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(orr_lsl)
                    regs[ip->d] = regs[ip->a] | (regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(orr_lsr)
                    regs[ip->d] = regs[ip->a] | (regs[ip->b] >> ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(eor_i)
                    regs[ip->d] = regs[ip->a] ^ ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(eor_lsl)
                    regs[ip->d] = regs[ip->a] ^ (regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(subs_i)
                    regs[ip->d] = sub_nzcv(regs[ip->a], ip->value, nzcv);
                    EKALYNX_NEXT();
                EKALYNX_CASE(mov_i)
                    regs[ip->d] = ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(mov_lsl)
                    regs[ip->d] = regs[ip->b] << ip->shift;
                    EKALYNX_NEXT();
                EKALYNX_CASE(mov_asr)
                    regs[ip->d] = static_cast<std::int32_t>(regs[ip->b]) >> ip->shift;
                    EKALYNX_NEXT();
                EKALYNX_CASE(mov_asr_r) {
                    const auto amount = regs[ip->a] & 255u;
                    regs[ip->d] = static_cast<std::uint32_t>(static_cast<std::int32_t>(regs[ip->b]) >> std::min(amount, 31u));
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(mov_lsr)
                    regs[ip->d] = regs[ip->b] >> ip->shift;
                    EKALYNX_NEXT();
                EKALYNX_CASE(mov_lsr_r) {
                    const auto amount = regs[ip->a] & 255u;
                    regs[ip->d] = amount < 32u ? (regs[ip->b] >> amount) : 0u;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(mov_lsr_s) {
                    const auto value = regs[ip->b];
                    const auto amount = ip->shift;
                    const auto result = value >> amount;
                    regs[ip->d] = result;
                    const auto carry = (value >> (amount - 1u)) & 1u;
                    nzcv = (nzcv & V) | (result ? 0u : Z) | (carry << 29);
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(rsbs_lsr)
                    regs[ip->d] = sub_nzcv(regs[ip->b] >> ip->shift, regs[ip->a], nzcv);
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmp_i)
                    nzcv = cmp_nzcv(regs[ip->a], ip->value);
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmn_i)
                    nzcv = cmn_nzcv(regs[ip->a], ip->value);
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmp_r)
                    nzcv = cmp_nzcv(regs[ip->a], regs[ip->b]);
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmp_lsl)
                    nzcv = cmp_nzcv(regs[ip->a], regs[ip->b] << ip->shift);
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmp_asr)
                    nzcv = cmp_nzcv(regs[ip->a], static_cast<std::uint32_t>(static_cast<std::int32_t>(regs[ip->b]) >> ip->shift));
                    EKALYNX_NEXT();
                EKALYNX_CASE(cmp_branch) {
                    nzcv = cmp_nzcv(regs[ip->a], regs[ip->b]);
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    remaining -= 2;
                    if (passes(ip->flags, nzcv))
                        EKALYNX_BRANCH_IDX(ip->aux);
                    ip += 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(cmp_i_branch) {
                    nzcv = cmp_nzcv(regs[ip->a], ip->value);
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    remaining -= 2;
                    if (passes(ip->flags, nzcv))
                        EKALYNX_BRANCH_IDX(ip->aux);
                    ip += 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(subs_i_branch) {
                    regs[ip->d] = sub_nzcv(regs[ip->a], ip->value, nzcv);
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    remaining -= 2;
                    if (passes(ip->flags, nzcv))
                        EKALYNX_BRANCH_IDX(ip->aux);
                    ip += 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(tst_i_branch) {
                    const auto result = regs[ip->a] & ip->value;
                    const auto c_bit = (ip->flags & 0x80u) ? ((ip->value & N) ? C : 0u) : (nzcv & C);
                    nzcv = (nzcv & V) | (result & N) | (result ? 0u : Z) | c_bit;
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    remaining -= 2;
                    if (passes(ip->flags & 0x0fu, nzcv))
                        EKALYNX_BRANCH_IDX(ip->aux);
                    ip += 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(lsrs_branch) {
                    const auto value = regs[ip->b];
                    const auto amount = ip->shift;
                    const auto result = value >> amount;
                    regs[ip->d] = result;
                    const auto carry = (value >> (amount - 1u)) & 1u;
                    nzcv = (nzcv & V) | (result ? 0u : Z) | (carry << 29);
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    remaining -= 2;
                    if (passes(ip->flags, nzcv))
                        EKALYNX_BRANCH_IDX(ip->aux);
                    ip += 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(and_i)
                    regs[ip->d] = regs[ip->a] & ip->value;
                    EKALYNX_NEXT();
                EKALYNX_CASE(tst_i) {
                    const auto result = regs[ip->a] & ip->value;
                    const auto c_bit = ip->flags ? ((ip->value & N) ? C : 0u) : (nzcv & C);
                    nzcv = (nzcv & V) | (result & N) | (result ? 0u : Z) | c_bit;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(tst_r) {
                    const auto result = regs[ip->a] & regs[ip->b];
                    nzcv = (nzcv & (C | V)) | (result & N) | (result ? 0u : Z);
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(ands_i) {
                    const auto result = regs[ip->a] & ip->value;
                    regs[ip->d] = result;
                    const auto c_bit = ip->flags ? ((ip->value & N) ? C : 0u) : (nzcv & C);
                    nzcv = (nzcv & V) | (result & N) | (result ? 0u : Z) | c_bit;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(call)
                    regs[14] = ip->value;
                    --remaining;
                    EKALYNX_BRANCH_IDX(ip->aux);
                EKALYNX_CASE(branch)
                    --remaining;
                    EKALYNX_BRANCH_IDX(ip->aux);
                EKALYNX_CASE(blx) {
                    const auto dst = regs[ip->b];
                    regs[14] = ip->value;
                    --remaining;
                    EKALYNX_BRANCH_ABS(dst);
                }
                EKALYNX_CASE(bx) {
                    const auto dst = regs[ip->b];
                    --remaining;
                    EKALYNX_BRANCH_ABS(dst);
                }
                EKALYNX_CASE(ldr_pc_literal) {
                    std::uint32_t dst;
                    if (!transfer.template operator()<false, false>(ip->value, dst))
                        goto done_at_ip;
                    --remaining;
                    EKALYNX_BRANCH_ABS(dst);
                }
                EKALYNX_CASE(ldr_pc_table) {
                    std::uint32_t dst = regs[ip->b];
                    if (!transfer.template operator()<false, false>(ip->value + (dst << ip->shift), dst))
                        goto done_at_ip;
                    --remaining;
                    EKALYNX_BRANCH_ABS(dst);
                }
                EKALYNX_CASE(ldr_lit) {
                    if (!transfer.template operator()<false, false>(ip->value, regs[ip->d]))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(ldr_pair) {
                    if (!transfer.template operator()<false, false>(regs[ip->a] + ip->value, regs[ip->d]))
                        goto done_at_ip;
                    if (remaining == 1) {
                        ++ip;
                        remaining = 0;
                        goto done_at_ip;
                    }
                    const auto& second = ip[1];
                    if (!transfer.template operator()<false, false>(regs[second.a] + second.value, regs[second.d])) {
                        ++ip;
                        --remaining;
                        goto done_at_ip;
                    }
                    ip += 2;
                    remaining -= 2;
                    if (!remaining) [[unlikely]]
                        goto done_at_ip;
                    EKALYNX_DISPATCH();
                }
                EKALYNX_CASE(ldr)
                    if (!transfer.template operator()<false, false>(regs[ip->a] + ip->value, regs[ip->d]))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(str)
                    if (!transfer.template operator()<true, false>(regs[ip->a] + ip->value, regs[ip->d]))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrb)
                    if (!transfer.template operator()<false, true>(regs[ip->a] + ip->value, regs[ip->d]))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrb_index) {
                    auto shift_val = regs[ip->b];
                    const auto shift_type = ip->flags & 3u;
                    const auto shift_amt = ip->shift;
                    if (shift_type == 0)
                        shift_val <<= shift_amt;
                    else if (shift_type == 1)
                        shift_val = shift_amt ? (shift_val >> shift_amt) : 0u;
                    else
                        shift_val = static_cast<std::uint32_t>(static_cast<std::int32_t>(shift_val) >> (shift_amt ? shift_amt : 31u));
                    const auto updated = regs[ip->a] + shift_val;
                    auto* p = ptr.template operator()<false, 1u>(updated);
                    if (!p)
                        goto done_at_ip;
                    regs[ip->d] = *p;
                    if (ip->flags & 4u)
                        regs[ip->a] = updated;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(strb)
                    if (!transfer.template operator()<true, true>(regs[ip->a] + ip->value, regs[ip->d]))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrh)
                    if (!halfword.template operator()<ldrh>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrsh)
                    if (!halfword.template operator()<ldrsh>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrsh_index)
                    if (!halfword.template operator()<ldrsh_index>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrsb_index)
                    if (!halfword.template operator()<ldrsb_index>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(strh)
                    if (!halfword.template operator()<strh>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldrh_index)
                    if (!halfword.template operator()<ldrh_index>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(strh_index)
                    if (!halfword.template operator()<strh_index>(*ip))
                        goto done_at_ip;
                    EKALYNX_NEXT();
                EKALYNX_CASE(ldr_index) {
                    const auto updated = regs[ip->a] + (regs[ip->b] << ip->shift);
                    if (!transfer.template operator()<false, false>(updated, regs[ip->d]))
                        goto done_at_ip;
                    if (ip->flags)
                        regs[ip->a] = updated;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(str_pair) {
                    const auto updated = regs[ip->a] + (regs[ip->b] << ip->shift);
                    if (remaining > 1) {
                        if (auto* dest = ptr.template operator()<true, 8u>(updated)) {
                            const std::uint32_t pair[] = { regs[ip->d], regs[ip->value] };
                            std::memcpy(dest, pair, sizeof(pair));
                            regs[ip->a] = updated;
                            ip += 2;
                            remaining -= 2;
                            if (!remaining) [[unlikely]]
                                goto done_at_ip;
                            EKALYNX_DISPATCH();
                        }
                    }
                    if (!transfer.template operator()<true, false>(updated, regs[ip->d]))
                        goto done_at_ip;
                    regs[ip->a] = updated;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(str_index) {
                    const auto updated = regs[ip->a] + (regs[ip->b] << ip->shift);
                    if (!transfer.template operator()<true, false>(updated, regs[ip->d]))
                        goto done_at_ip;
                    if (ip->flags)
                        regs[ip->a] = updated;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(ldrb_post) {
                    const auto a = regs[ip->a];
                    if (!transfer.template operator()<false, true>(a, regs[ip->d]))
                        goto done_at_ip;
                    regs[ip->a] = a + ip->value;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(strb_post) {
                    const auto a = regs[ip->a];
                    if (!transfer.template operator()<true, true>(a, regs[ip->d]))
                        goto done_at_ip;
                    regs[ip->a] = a + ip->value;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(ldr_post) {
                    const auto a = regs[ip->a];
                    if (!transfer.template operator()<false, false>(a, regs[ip->d]))
                        goto done_at_ip;
                    regs[ip->a] = a + ip->value;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(str_post) {
                    const auto a = regs[ip->a];
                    if (!transfer.template operator()<true, false>(a, regs[ip->d]))
                        goto done_at_ip;
                    regs[ip->a] = a + ip->value;
                    EKALYNX_NEXT();
                }
                EKALYNX_CASE(ldm)
                    if (!run_multiple.template operator()<false>())
                        goto done_at_ip;
                    if (ip->value & 0x8000u) {
                        const auto dst = regs[15];
                        --remaining;
                        EKALYNX_BRANCH_ABS(dst);
                    }
                    EKALYNX_NEXT();
                EKALYNX_CASE(stm)
                    if (!run_multiple.template operator()<true>())
                        goto done_at_ip;
                    EKALYNX_NEXT();
                default:
#if defined(_MSC_VER)
                    __assume(0);
#else
                    __builtin_unreachable();
#endif
                }

            chain_arm_target:
                if (remaining && !stopped_.load(std::memory_order_relaxed)) {
                    const auto next_page = target >> 12;
                    const auto next_key = (std::uint64_t(asid_) << 21) | (next_page << 1);
                    auto* next_slot = recent_[page_slot(next_page, false)];
                    if (next_slot && next_slot->key == next_key && next_slot->arm_ops) [[likely]] {
                        slot = next_slot;
                        ops = next_slot->arm_ops.get();
                        base = target & ~4095u;
                        ip = ops + ((target & 4095u) >> 2);
                        EKALYNX_DISPATCH();
                    }
                }
                retired_ = budget - remaining;
                state_.cpsr = cpsr_low | nzcv;
                state_.set_pc(target);
                return;

#undef EKALYNX_BRANCH_ABS
#undef EKALYNX_BRANCH_IDX
#undef EKALYNX_CASE
#undef EKALYNX_NEXT
#undef EKALYNX_DISPATCH
#if defined(__GNUC__)
#undef EKALYNX_JUMP
#endif
            }
        done_at_ip:
            retired_ = budget - remaining;
            state_.cpsr = cpsr_low | nzcv;
            state_.set_pc(base + 4u * static_cast<unsigned>(ip - ops));
        }

        EKALYNX_NOINLINE void interpreter::run_thumb_page(std::uint32_t budget) {
            const auto start = state_.get_pc();
            const auto base = start & ~4095u;
            auto& slot = lookup_page(base >> 12, true);
            const auto* ops = slot.thumb_ops.get();
            if (!ops) {
                ops = decode_thumb_page_table(slot, base);
                if (!ops)
                    return;
            }
            auto& regs = state_.cpu_registers;
            unsigned index = (start & 4095) >> 1;
            // Keep an incoming N=Z=1 representable until a guest ALU operation replaces both flags.
            std::int64_t nz = (state_.cpsr & N ? -(1ll << 32) : 0) + !(state_.cpsr & Z);
            auto negative = [&] { return nz < 0; };
            auto zero = [&] { return static_cast<std::uint32_t>(nz) == 0; };
            bool c = state_.cpsr & C, v = state_.cpsr & V;
            auto commit = [&] {
                state_.set_pc(base + 2 * index);
                state_.cpsr = (state_.cpsr & ~(N | Z | C | V)) | (negative() ? N : 0) | (zero() ? Z : 0) | (c ? C : 0)
                    | (v ? V : 0);
            };
            auto add_flags = [&](std::uint32_t a, std::uint32_t b) {
                const auto r = a + b;
                c = r < a;
                v = (~(a ^ b) & (a ^ r)) >> 31;
                return r;
            };
            auto sub_flags = [&](std::uint32_t a, std::uint32_t b) {
                const auto r = a - b;
                c = a >= b;
                v = ((a ^ b) & (a ^ r)) >> 31;
                return r;
            };
            auto ptr_inline = [&]<bool Store, unsigned Size>(address addr) -> std::uint8_t* {
                const auto& entry = (Store ? write_tlb_ : read_tlb_)[(addr >> 12) & 511u];
                if (entry.tag != (addr & ~4095u))
                    return nullptr;
                if constexpr (Size != 1) {
                    if ((addr & 4095u) > 4096u - Size)
                        return nullptr;
                }
                return reinterpret_cast<std::uint8_t*>(entry.host_delta + addr);
            };
            auto transfer = [&]<typename U, bool store>(address addr, unsigned dst) {
                auto* ptr = ptr_inline.template operator()<store, sizeof(U)>(addr);
                if (!ptr)
                    return false;
                U value;
                if constexpr (store) {
                    value = static_cast<U>(regs[dst]);
                    std::memcpy(ptr, &value, sizeof(U));
                } else {
                    std::memcpy(&value, ptr, sizeof(U));
                    regs[dst] = value;
                }
                return true;
            };
            auto remaining = budget - retired_;
            thumb::op op;
            std::uint32_t lhs = 0;
            unsigned rhs = 0;
            std::uint32_t result = 0;
            if (!remaining || index >= 2048u) [[unlikely]]
                goto done;

            {
                using enum thumb::code;
#if defined(__GNUC__)
#define EKALYNX_THUMB_HANDLER(name) &&thumb_##name,
                static const void* const thumb_handlers[] = { EKALYNX_THUMB_CODES(EKALYNX_THUMB_HANDLER) };
#undef EKALYNX_THUMB_HANDLER
#define THUMB_DISPATCH()                                                 \
    do {                                                                 \
        op = ops[index];                                                 \
        lhs = regs[op.lhs];                                              \
        rhs = op.rhs;                                                    \
        const void* _h = thumb_handlers[static_cast<unsigned>(op.kind)]; \
        asm volatile("" : "+r"(_h) : "i"(__COUNTER__));                  \
        goto *_h;                                                        \
    } while (0)
#define THUMB_CASE(name) thumb_##name:
#else
                thumb::code kind = thumb::code::other;
#define THUMB_DISPATCH()                \
    do {                                \
        op = ops[index];                \
        lhs = regs[op.lhs];             \
        rhs = op.rhs;                   \
        kind = op.kind;                 \
        goto thumb_dispatch_switch;     \
    } while (0)
#define THUMB_CASE(name) case thumb::code::name:
#endif
#define THUMB_NEXT()                                \
    do {                                            \
        ++index;                                    \
        if (!--remaining) [[unlikely]]              \
            goto done;                              \
        THUMB_DISPATCH();                           \
    } while (0)
#define THUMB_NEXT_NZ(val)                          \
    do {                                            \
        const auto _v = (val);                      \
        nz = static_cast<std::int32_t>(_v);         \
        regs[op.dst] = _v;                          \
        THUMB_NEXT();                               \
    } while (0)
#define THUMB_BRANCH()                              \
    do {                                            \
        if (index >= 2048u || !remaining) [[unlikely]] \
            goto done;                              \
        THUMB_DISPATCH();                           \
    } while (0)

                THUMB_DISPATCH();
#if !defined(__GNUC__)
            thumb_dispatch_switch:
#endif
                switch (
#if defined(__GNUC__)
                    op.kind
#else
                    kind
#endif
                ) {
                THUMB_CASE(other)
                    goto done;
                THUMB_CASE(hint)
                    THUMB_NEXT();
                THUMB_CASE(load_pair) {
                    if (!transfer.template operator()<std::uint32_t, false>(lhs + 4 * rhs, op.dst))
                        goto done;
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto next = ops[++index];
                    --remaining;
                    if (!transfer.template operator()<std::uint32_t, false>(
                            regs[next.lhs] + 4 * next.rhs, next.dst))
                        goto done;
                    THUMB_NEXT();
                }
                THUMB_CASE(load_move) {
                    if (!transfer.template operator()<std::uint32_t, false>(lhs + 4 * rhs, op.dst))
                        goto done;
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto next = ops[++index];
                    --remaining;
                    auto value = regs[next.lhs];
                    regs[next.dst] = value;
                    nz = static_cast<std::int32_t>(value);
                    THUMB_NEXT();
                }
                THUMB_CASE(shift_load_half) {
                    const auto shifted = lhs << rhs;
                    regs[op.dst] = shifted;
                    nz = static_cast<std::int32_t>(shifted);
                    c = (lhs >> (32 - rhs)) & 1;
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto next = ops[++index];
                    --remaining;
                    if (!transfer.template operator()<std::uint16_t, false>(regs[next.lhs] + regs[next.rhs], next.dst))
                        goto done;
                    THUMB_NEXT();
                }
                THUMB_CASE(store_add) {
                    if (!transfer.template operator()<std::uint32_t, true>(lhs + 4 * rhs, op.dst))
                        goto done;
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto next = ops[++index];
                    --remaining;
                    const auto sum = add_flags(regs[next.lhs], regs[next.rhs]);
                    regs[next.dst] = sum;
                    nz = static_cast<std::int32_t>(sum);
                    THUMB_NEXT();
                }
                THUMB_CASE(mov_lsl)
                    result = lhs;
                    if (remaining > 1) {
                        const auto amount = ops[++index].rhs;
                        c = (lhs >> (32 - amount)) & 1;
                        result <<= amount;
                        --remaining;
                    }
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(cmp_branch) {
                    const auto right = regs[rhs];
                    result = sub_flags(lhs, right);
                    nz = static_cast<std::int32_t>(result);
                    if (remaining > 1) {
                        const auto branch = ops[++index];
                        --remaining;
                        bool take;
                        switch (branch.dst >> 1) {
                        case 0:
                            take = zero();
                            break;
                        case 1:
                            take = c;
                            break;
                        case 2:
                            take = negative();
                            break;
                        case 3:
                            take = v;
                            break;
                        case 4:
                            take = lhs > right;
                            break;
                        case 5:
                            take = static_cast<std::int32_t>(lhs) >= static_cast<std::int32_t>(right);
                            break;
                        default:
                            take = static_cast<std::int32_t>(lhs) > static_cast<std::int32_t>(right);
                            break;
                        }
                        if (take != bool(branch.dst & 1)) {
                            index += 2 + static_cast<std::int8_t>(branch.rhs);
                            --remaining;
                            THUMB_BRANCH();
                        }
                    }
                    THUMB_NEXT();
                }
                THUMB_CASE(mov_i)
                    THUMB_NEXT_NZ(rhs);
                THUMB_CASE(lsl)
                    result = lhs << rhs;
                    if (rhs)
                        c = (lhs >> (32 - rhs)) & 1;
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(lsr)
                    result = shift(lhs, 1, rhs, true, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(asr)
                    result = shift(lhs, 2, rhs, true, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(lsl_r)
                    result = shift(lhs, 0, regs[rhs] & 255, false, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(lsr_r)
                    result = shift(lhs, 1, regs[rhs] & 255, false, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(asr_r)
                    result = shift(lhs, 2, regs[rhs] & 255, false, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(ror)
                    result = shift(lhs, 3, regs[rhs] & 255, false, c);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(add_i)
                    result = add_flags(lhs, rhs);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(sub_i)
                    result = sub_flags(lhs, rhs);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(cmp_i)
                    nz = static_cast<std::int32_t>(sub_flags(lhs, rhs));
                    THUMB_NEXT();
                THUMB_CASE(add)
                    result = add_flags(lhs, regs[rhs]);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(sub)
                    result = sub_flags(lhs, regs[rhs]);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(cmp)
                    nz = static_cast<std::int32_t>(sub_flags(lhs, regs[rhs]));
                    THUMB_NEXT();
                THUMB_CASE(cmp_high)
                    nz = static_cast<std::int32_t>(sub_flags(lhs, regs[rhs]));
                    THUMB_NEXT();
                THUMB_CASE(adc) {
                    const auto right = regs[rhs];
                    result = lhs + right + c;
                    c = result < lhs || (c && result == lhs);
                    v = (~(lhs ^ right) & (lhs ^ result)) >> 31;
                    THUMB_NEXT_NZ(result);
                }
                THUMB_CASE(sbc) {
                    const auto right = regs[rhs];
                    result = lhs - right - !c;
                    c = lhs > right || (c && lhs == right);
                    v = ((lhs ^ right) & (lhs ^ result)) >> 31;
                    THUMB_NEXT_NZ(result);
                }
                THUMB_CASE(neg)
                    result = sub_flags(0, regs[rhs]);
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(cmn)
                    nz = static_cast<std::int32_t>(add_flags(lhs, regs[rhs]));
                    THUMB_NEXT();
                THUMB_CASE(mul)
                    result = lhs * regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(bit_and)
                    result = lhs & regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(tst)
                    nz = static_cast<std::int32_t>(lhs & regs[rhs]);
                    THUMB_NEXT();
                THUMB_CASE(bit_xor)
                    result = lhs ^ regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(bit_or)
                    result = lhs | regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(mvn)
                    result = ~regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(bic)
                    result = lhs & ~regs[rhs];
                    THUMB_NEXT_NZ(result);
                THUMB_CASE(mov)
                    regs[op.dst] = regs[rhs];
                    THUMB_NEXT();
                THUMB_CASE(add_high)
                    regs[op.dst] += regs[rhs];
                    THUMB_NEXT();
                THUMB_CASE(adr)
                    regs[op.dst] = (op.lhs == 15 ? (base + 2 * index + 4) & ~3u : lhs) + 4 * rhs;
                    THUMB_NEXT();
                THUMB_CASE(sp_add)
                    regs[13] += 4 * rhs;
                    THUMB_NEXT();
                THUMB_CASE(sp_sub)
                    regs[13] -= 4 * rhs;
                    THUMB_NEXT();
                THUMB_CASE(call_pair) {
                    const auto pc = base + 2 * index;
                    const auto high = static_cast<std::int32_t>(((op.lhs << 8) | rhs) << 21) >> 21;
                    regs[14] = pc + 4 + (static_cast<std::uint32_t>(high) << 12);
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto low = ops[index + 1];
                    const auto target = regs[14] + (((low.lhs << 8) | low.rhs) << 1);
                    regs[14] = (pc + 4) | 1;
                    remaining -= 2;
                    index = (target - base) >> 1;
                    THUMB_BRANCH();
                }
                THUMB_CASE(call_arm_pair) {
                    const auto pc = base + 2 * index;
                    const auto high = static_cast<std::int32_t>(((op.lhs << 8) | rhs) << 21) >> 21;
                    regs[14] = pc + 4 + (static_cast<std::uint32_t>(high) << 12);
                    if (remaining == 1)
                        THUMB_NEXT();
                    const auto low = ops[index + 1];
                    const auto target = regs[14] + (((low.lhs << 8) | low.rhs) << 1);
                    regs[14] = (pc + 4) | 1;
                    remaining -= 2;
                    retired_ = budget - remaining;
                    commit();
                    this->exchange(target & ~3u);
                    return;
                }
                THUMB_CASE(call_hi)
                    regs[14] = base + 2 * index + 4 + (static_cast<std::uint32_t>((op.lhs << 8) | rhs) << 12);
                    if (op.lhs & 4)
                        regs[14] -= 1u << 23;
                    THUMB_NEXT();
                THUMB_CASE(exchange) {
                    const auto target = lhs;
                    if (target & 1) {
                        index = (target - base) >> 1;
                        --remaining;
                        THUMB_BRANCH();
                    }
                    retired_ = budget - remaining + 1;
                    commit();
                    this->exchange(target);
                    return;
                }
                THUMB_CASE(call_exchange) {
                    const auto target = lhs;
                    regs[14] = (base + 2 * index + 2) | 1;
                    if (target & 1) {
                        index = (target - base) >> 1;
                        --remaining;
                        THUMB_BRANCH();
                    }
                    retired_ = budget - remaining + 1;
                    commit();
                    this->exchange(target);
                    return;
                }
                THUMB_CASE(call_arm) {
                    const auto target = (regs[14] + (((op.lhs << 8) | rhs) << 1)) & ~3u;
                    regs[14] = (base + 2 * index + 2) | 1;
                    if (target & 1) {
                        index = (target - base) >> 1;
                        --remaining;
                        THUMB_BRANCH();
                    }
                    retired_ = budget - remaining + 1;
                    commit();
                    this->exchange(target);
                    return;
                }
                THUMB_CASE(call_lo) {
                    const auto target = regs[14] + (((op.lhs << 8) | rhs) << 1);
                    regs[14] = (base + 2 * index + 2) | 1;
                    index = (target - base) >> 1;
                    --remaining;
                    THUMB_BRANCH();
                }
                THUMB_CASE(push_range) {
                    const auto count = rhs >> 4, bytes = 4u * (count + op.dst);
                    const auto address = lhs - bytes;
                    auto* ptr = tlb_ptr(address, bytes, true);
                    if (!ptr)
                        goto done;
                    auto* low = regs.data() + (rhs & 7);
                    regs[13] = address;
                    transfer_low_registers<true>(ptr, low, count);
                    if (op.dst)
                        std::memcpy(ptr + count * 4, &regs[14], 4);
                    THUMB_NEXT();
                }
                THUMB_CASE(pop_range) {
                    const auto count = rhs >> 4, bytes = 4u * (count + op.dst);
                    auto* ptr = tlb_ptr(lhs, bytes, false);
                    if (!ptr)
                        goto done;
                    auto* low = regs.data() + (rhs & 7);
                    regs[13] = lhs + bytes;
                    transfer_low_registers<false>(ptr, low, count);
                    if (op.dst) {
                        std::uint32_t target;
                        std::memcpy(&target, ptr + count * 4, 4);
                        if (target & 1) {
                            index = (target - base) >> 1;
                            --remaining;
                            THUMB_BRANCH();
                        }
                        retired_ = budget - remaining + 1;
                        commit();
                        this->exchange(target);
                        return;
                    }
                    THUMB_NEXT();
                }
                THUMB_CASE(multi_load) {
                    const unsigned mask = rhs | (op.dst << 15);
                    const auto bytes = 4u * std::popcount(mask);
                    auto* ptr = tlb_ptr(lhs, bytes, false);
                    if (!ptr)
                        goto done;
                    regs[op.lhs] = lhs + bytes;
                    for (auto pending = mask; pending; pending &= pending - 1, ptr += 4)
                        std::memcpy(&regs[std::countr_zero(pending)], ptr, 4);
                    if (mask & 0x8000) {
                        auto target = regs[15];
                        --remaining;
                        retired_ = budget - remaining;
                        commit();
                        this->exchange(target);
                        return;
                    }
                    THUMB_NEXT();
                }
                THUMB_CASE(multi_store) {
                    const bool stack = op.lhs == 13;
                    const unsigned mask = rhs | (op.dst << 14);
                    const auto bytes = 4u * std::popcount(mask);
                    const auto address = stack ? lhs - bytes : lhs;
                    auto* ptr = tlb_ptr(address, bytes, true);
                    if (!ptr)
                        goto done;
                    regs[op.lhs] = stack ? address : lhs + bytes;
                    for (auto pending = mask; pending; pending &= pending - 1, ptr += 4)
                        std::memcpy(ptr, &regs[std::countr_zero(pending)], 4);
                    THUMB_NEXT();
                }
                THUMB_CASE(branch_cond) {
                    bool taken;
                    switch (op.dst >> 1) {
                    case 0:
                        taken = zero();
                        break;
                    case 1:
                        taken = c;
                        break;
                    case 2:
                        taken = negative();
                        break;
                    case 3:
                        taken = v;
                        break;
                    case 4:
                        taken = c && !zero();
                        break;
                    case 5:
                        taken = negative() == v;
                        break;
                    default:
                        taken = !zero() && negative() == v;
                        break;
                    }
                    if (taken != bool(op.dst & 1)) {
                        index += 2 + static_cast<std::int8_t>(rhs);
                        --remaining;
                        THUMB_BRANCH();
                    }
                    THUMB_NEXT();
                }
                THUMB_CASE(branch)
                    index += 2 + (static_cast<std::int32_t>(((op.lhs << 8) | rhs) << 21) >> 21);
                    --remaining;
                    THUMB_BRANCH();
                THUMB_CASE(ldr_pc)
                    if (!transfer.template operator()<std::uint32_t, false>(((base + 2 * index + 4) & ~3u) + 4 * rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldr)
                    if (!transfer.template operator()<std::uint32_t, false>(lhs + 4 * rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(str)
                    if (!transfer.template operator()<std::uint32_t, true>(lhs + 4 * rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrb)
                    if (!transfer.template operator()<std::uint8_t, false>(lhs + rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(strb)
                    if (!transfer.template operator()<std::uint8_t, true>(lhs + rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrh)
                    if (!transfer.template operator()<std::uint16_t, false>(lhs + 2 * rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(strh)
                    if (!transfer.template operator()<std::uint16_t, true>(lhs + 2 * rhs, op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldr_r)
                    if (!transfer.template operator()<std::uint32_t, false>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(str_r)
                    if (!transfer.template operator()<std::uint32_t, true>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrb_r)
                    if (!transfer.template operator()<std::uint8_t, false>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(strb_r)
                    if (!transfer.template operator()<std::uint8_t, true>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrh_r)
                    if (!transfer.template operator()<std::uint16_t, false>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(strh_r)
                    if (!transfer.template operator()<std::uint16_t, true>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrsb_r)
                    if (!transfer.template operator()<std::int8_t, false>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                THUMB_CASE(ldrsh_r)
                    if (!transfer.template operator()<std::int16_t, false>(lhs + regs[rhs], op.dst))
                        goto done;
                    THUMB_NEXT();
                default:
                    goto done;
                }
#undef THUMB_BRANCH
#undef THUMB_NEXT_NZ
#undef THUMB_NEXT
#undef THUMB_CASE
#undef THUMB_DISPATCH
            }
        done:
            retired_ = budget - remaining;
            commit();
        }

        void interpreter::execute(instruction op, std::uint32_t pc, unsigned size) {
            const auto bits = op.bits;
            const unsigned rn = bits >> 16 & 15, rd = bits >> 12 & 15, rm = bits & 15;
            auto& regs = state_.cpu_registers;
            const auto next = pc + size;
            auto reg = [&](unsigned index) { return index == 15 ? pc + 2 * size : regs[index]; };
            auto& flags = state_.cpsr;
            auto nz = [&](std::uint32_t value) { flags = (flags & ~(N | Z)) | (value & N) | (value ? 0 : Z); };
            switch (op.op) {
            case opcode::thumb_prefix:
                regs[14] = pc + 4 + (static_cast<std::uint32_t>(static_cast<std::int32_t>(bits << 21) >> 21) << 12);
                break;
            case opcode::thumb_call: {
                auto target = regs[14] + ((bits & 2047) << 1);
                regs[14] = next | 1;
                exchange((bits >> 11) == 31 ? target | 1 : target & ~3u);
                return;
            }
            case opcode::thumb_branch: {
                const auto off = (bits >> 11) == 28 ? static_cast<std::int32_t>(bits << 21) >> 20
                                                    : static_cast<std::int32_t>(bits << 24) >> 23;
                regs[15] = pc + 4 + off;
                return;
            }
            case opcode::branch: {
                auto target = pc + 8 + (static_cast<std::int32_t>(bits << 8) >> 6);
                if (op.condition == 15) {
                    regs[14] = next;
                    exchange(target | ((bits >> 23) & 2) | 1);
                } else {
                    if (bits & (1 << 24))
                        regs[14] = next;
                    regs[15] = target;
                }
                return;
            }
            case opcode::exchange: {
                const auto target = reg(rm);
                if ((bits & 0x30) == 0x30)
                    regs[14] = next | (size == 2);
                exchange(target);
                return;
            }
            case opcode::hint:
                break;
            case opcode::read_status:
                regs[rd] = flags;
                break;
            case opcode::write_flags: {
                const auto mask = user_status_mask(bits);
                const auto value = bits & (1u << 25) ? std::rotr(bits & 255u, int((bits >> 7) & 30)) : regs[rm];
                flags = (flags & ~mask) | (value & mask);
                break;
            }
            case opcode::barrier:
                std::atomic_thread_fence(std::memory_order_seq_cst);
                break;
            case opcode::feature_register:
                if ((bits & 0xf00) == 0xf00)
                    regs[rd] = 0; // The HLE kernel only initializes TPIDRURW.
                else if (rn == 0)
                    regs[rd] = arm11_fpsid;
                else
                    regs[rd] = rn == 7 ? arm11_mvfr0 : arm11_mvfr1;
                break;
            case opcode::swap: {
                const auto addr = regs[rn];
                const bool byte = bits & (1u << 22);
                if (!byte && (addr & 3)) {
                    exception_handler(exception_type_access_violation_read, addr);
                    stopped_ = true;
                    return;
                }
                const bool ok = byte
                    ? swap_memory(addr, static_cast<std::uint8_t>(regs[rm]), regs[rd], read_8bit, exclusive_write_8bit)
                    : swap_memory(addr, regs[rm], regs[rd], read_32bit, exclusive_write_32bit);
                if (!ok) {
                    stopped_ = true;
                    return;
                }
                break;
            }
            case opcode::dual_multiply:
                dual_multiply(bits, regs, flags);
                break;
            case opcode::multiply_accumulate_words: {
                const auto product = std::uint64_t(regs[rm]) * regs[(bits >> 8) & 15];
                const auto sum = product + regs[rd] + regs[rn];
                regs[rd] = static_cast<std::uint32_t>(sum);
                regs[rn] = static_cast<std::uint32_t>(sum >> 32);
                break;
            }
            case opcode::multiply_high: {
                const auto left = static_cast<std::int32_t>(regs[rm]);
                const auto right = static_cast<std::int32_t>(regs[(bits >> 8) & 15]);
                const auto product = static_cast<std::uint64_t>(std::int64_t(left) * right);
                const auto acc = (rd == 15 ? 0 : std::uint64_t(regs[rd])) << 32;
                const auto result = (bits & 64 ? acc - product : acc + product) + (bits & 32 ? 0x80000000u : 0u);
                regs[rn] = static_cast<std::uint32_t>(result >> 32);
                break;
            }
            case opcode::long_multiply: {
                const auto a = regs[rm], b = regs[bits >> 8 & 15];
                std::uint64_t value = bits & (1u << 22)
                    ? static_cast<std::uint64_t>(
                          std::int64_t(static_cast<std::int32_t>(a)) * static_cast<std::int32_t>(b))
                    : std::uint64_t(a) * b;
                if (bits & (1u << 21))
                    value += (std::uint64_t(regs[rn]) << 32) | regs[rd];
                regs[rd] = static_cast<std::uint32_t>(value);
                regs[rn] = static_cast<std::uint32_t>(value >> 32);
                if (bits & (1u << 20))
                    flags = (flags & ~(N | Z)) | (regs[rn] & N) | (value ? 0 : Z);
                break;
            }
            case opcode::breakpoint:
                exception_handler(exception_type_breakpoint, pc);
                if (stopped_ || state_.get_pc() != pc)
                    return;
                break;
            case opcode::reverse_bytes: {
                const auto value = regs[rm];
                if (!(bits & 128))
                    regs[rd] = std::rotl(value & 0xff00ff00, 8) | std::rotr(value & 0x00ff00ff, 8);
                else {
                    const auto halves = ((value & 0x00ff00ff) << 8) | ((value & 0xff00ff00) >> 8);
                    regs[rd] = bits & (1u << 22) ? static_cast<std::int16_t>(halves) : halves;
                }
                break;
            }
            case opcode::extend: {
                const auto value = std::rotr(regs[rm], int((bits >> 10) & 3) * 8);
                const auto base = rn == 15 ? 0u : regs[rn];
                const bool sign = !(bits & (1u << 22));
                auto byte = [sign](std::uint32_t v) -> std::uint32_t {
                    return sign ? static_cast<std::int8_t>(v) : static_cast<std::uint8_t>(v);
                };
                switch ((bits >> 20) & 3) {
                case 0:
                    regs[rd] = ((base + byte(value)) & 65535) | (((base >> 16) + byte(value >> 16)) << 16);
                    break;
                case 2:
                    regs[rd] = base + byte(value);
                    break;
                default:
                    regs[rd] = base + (sign ? static_cast<std::int16_t>(value) : static_cast<std::uint16_t>(value));
                    break;
                }
                break;
            }
            case opcode::set_endian:
                flags = (flags & ~0x200u) | (bits & 0x200u);
                break;
            case opcode::count_leading_zeros:
                regs[rd] = std::countl_zero(regs[rm]);
                break;
            case opcode::thread_id:
                if (bits & (1u << 20))
                    regs[rd] = state_.uprw;
                else
                    state_.uprw = regs[rd];
                break;
            case opcode::parallel_arithmetic:
                regs[rd] = parallel_arithmetic(bits, regs[rn], regs[rm], flags);
                break;
            case opcode::pack_halves: {
                const auto amount = (bits >> 7) & 31;
                if (bits & 64) {
                    const auto low = static_cast<std::int32_t>(regs[rm]) >> (amount ? amount : 31);
                    regs[rd] = (regs[rn] & 0xffff0000) | (low & 0xffff);
                } else {
                    regs[rd] = (regs[rn] & 0xffff) | ((regs[rm] << amount) & 0xffff0000);
                }
                break;
            }
            case opcode::saturate:
                regs[rd] = saturate_operand(bits, regs[rm], flags);
                break;
            case opcode::sum_byte_distances: {
                auto sum = rd == 15 ? 0 : regs[rd];
                const auto right = regs[(bits >> 8) & 15];
                for (unsigned offset = 0; offset < 32; offset += 8) {
                    const int a = (regs[rm] >> offset) & 255, b = (right >> offset) & 255;
                    sum += static_cast<unsigned>(std::abs(a - b));
                }
                regs[rn] = sum;
                break;
            }
            case opcode::select_bytes: {
                std::uint32_t mask = 0;
                for (unsigned i = 0; i < 4; ++i)
                    if (flags & (1u << (16 + i)))
                        mask |= 0xffu << (8 * i);
                regs[rd] = (regs[rn] & mask) | (regs[rm] & ~mask);
                break;
            }
            case opcode::signed_multiply:
                signed_multiply(bits, regs, flags);
                break;
            case opcode::saturating_add_sub: {
                auto right = static_cast<std::int32_t>(regs[rn]);
                if (bits & (1u << 22))
                    right = saturate_signed(std::int64_t(right) * 2, flags);
                const auto left = std::int64_t(static_cast<std::int32_t>(regs[rm]));
                regs[rd] = saturate_signed(bits & (1u << 21) ? left - right : left + right, flags);
                break;
            }
            case opcode::vfp_arithmetic:
                execute_vfp_arithmetic(bits);
                break;
            case opcode::vfp_move_double: {
                const unsigned first = vfp_move_pair(bits);
                if (bits & (1u << 20)) {
                    regs[rd] = state_.fpu_registers[first];
                    regs[rn] = state_.fpu_registers[first + 1];
                } else {
                    state_.fpu_registers[first] = regs[rd];
                    state_.fpu_registers[first + 1] = regs[rn];
                }
                break;
            }
            case opcode::vfp_int_to_double: {
                convert_integer_to_double(state_.fpu_registers, 2 * rd + ((bits & (1u << 22)) ? 32 : 0),
                    2 * rm + ((bits >> 5) & 1), bits & 128);
                break;
            }
            case opcode::vfp_move: {
                auto& single = state_.fpu_registers[vfp_move_word(bits)];
                if (bits & (1u << 20))
                    regs[rd] = single;
                else
                    single = regs[rd];
                break;
            }
            case opcode::vfp_status:
                if (!(bits & (1u << 20)))
                    state_.fpscr = regs[rd];
                else if (rd == 15)
                    flags = (flags & 0x0fffffffu) | (state_.fpscr & 0xf0000000u);
                else
                    regs[rd] = state_.fpscr;
                break;
            case opcode::vfp_multiple:
            case opcode::vfp_transfer: {
                const bool multiple = op.op == opcode::vfp_multiple;
                const bool load = bits & (1u << 20), wide = bits & (1u << 8);
                const unsigned high = (bits >> 22) & 1;
                const unsigned first = 2 * rd + (wide ? 32 * high : high);
                const auto offset = (bits & 255) * 4;
                const auto base = rn == 15 ? reg(rn) & ~3u : reg(rn);
                const auto updated = bits & (1u << 23) ? base + offset : base - offset;
                const auto addr = multiple && (bits & (1u << 23)) ? base : updated;
                const auto count = multiple ? vfp_payload_words(bits) : wide ? 2u : 1u;
                auto* words = state_.fpu_registers.data() + first;
                if (!(flags & 0x200)) {
                    if (auto* host = tlb_ptr(addr, count * 4, !load)) {
                        if (load)
                            std::memcpy(words, host, 4 * count);
                        else
                            std::memcpy(host, words, 4 * count);
                    } else {
                        for (unsigned i = 0; i < count; ++i) {
                            if (load)
                                words[i] = memory<std::uint32_t>(addr + 4 * i, true);
                            else
                                memory<std::uint32_t>(addr + 4 * i, false, words[i]);
                        }
                    }
                } else {
                    for (unsigned i = 0; i < count; ++i) {
                        const auto lane = wide ? i ^ 1u : i;
                        if (load)
                            words[lane] = memory<std::uint32_t>(addr + 4 * i, true);
                        else
                            memory<std::uint32_t>(addr + 4 * i, false, words[lane]);
                    }
                }
                if (multiple && (bits & (1u << 21)))
                    regs[rn] = updated;
                break;
            }
            case opcode::clear_exclusive:
                monitor_->clear_exclusive();
                break;
            case opcode::exclusive_read: {
                const auto addr = regs[rn];
                switch ((bits >> 21) & 3) {
                case 0:
                    regs[rd] = data_order(monitor_->exclusive_read32(this, addr));
                    break;
                case 1: {
                    const auto value = monitor_->exclusive_read64(this, addr);
                    regs[rd] = data_order(static_cast<std::uint32_t>(value));
                    regs[rd + 1] = data_order(static_cast<std::uint32_t>(value >> 32));
                    break;
                }
                case 2:
                    regs[rd] = monitor_->exclusive_read8(this, addr);
                    break;
                case 3:
                    regs[rd] = data_order(monitor_->exclusive_read16(this, addr));
                    break;
                }
                break;
            }
            case opcode::exclusive_write: {
                const auto addr = regs[rn];
                bool success;
                switch ((bits >> 21) & 3) {
                case 0:
                    success = monitor_->exclusive_write32(this, addr, data_order(regs[rm]));
                    break;
                case 1:
                    success = monitor_->exclusive_write64(
                        this, addr, (std::uint64_t(data_order(regs[rm + 1])) << 32) | data_order(regs[rm]));
                    break;
                case 2:
                    success = monitor_->exclusive_write8(this, addr, static_cast<std::uint8_t>(regs[rm]));
                    break;
                default:
                    success = monitor_->exclusive_write16(this, addr, data_order(static_cast<std::uint16_t>(regs[rm])));
                    break;
                }
                regs[rd] = !success;
                break;
            }
            case opcode::supervisor:
                regs[15] = next;
                system_call_handler(bits & 0xffffff);
                monitor_->clear_exclusive();
                return;
            case opcode::data:
                regs[15] = data_processing(bits, regs, flags, pc, size);
                return;
            case opcode::multiply: {
                auto result = regs[rm] * regs[bits >> 8 & 15];
                if (bits & (1 << 21))
                    result += regs[rd];
                regs[rn] = result;
                if (bits & (1 << 20))
                    nz(result);
                break;
            }
            case opcode::double_transfer:
            case opcode::transfer:
            case opcode::half: {
                const bool half = op.op != opcode::transfer, load = bits & (1 << 20);
                const bool pre = bits & (1 << 24), wb = !pre || (bits & (1 << 21));
                std::uint32_t offset;
                if (half)
                    offset = bits & (1 << 22) ? ((bits >> 4) & 0xf0) | rm : regs[rm];
                else if (bits & (1 << 25)) {
                    bool carry = flags & C;
                    offset = shift(reg(rm), bits >> 5 & 3, bits >> 7 & 31, true, carry);
                } else
                    offset = bits & 4095;
                auto base = reg(rn);
                if (rn == 15 && size == 2)
                    base &= ~3u;
                const auto updated = bits & (1 << 23) ? base + offset : base - offset;
                const auto addr = pre ? updated : base;
                const auto value = reg(rd);
                if (wb)
                    regs[rn] = updated;
                if (op.op == opcode::double_transfer) {
                    if (bits & 32) {
                        memory<std::uint32_t>(addr, false, value);
                        memory<std::uint32_t>(addr + 4, false, regs[rd + 1]);
                    } else {
                        regs[rd] = memory<std::uint32_t>(addr, true);
                        regs[rd + 1] = memory<std::uint32_t>(addr + 4, true);
                    }
                    break;
                }
                std::uint32_t result;
                if (half && (bits & 0x60) == 0x40)
                    result = static_cast<std::int8_t>(memory<std::uint8_t>(addr, true));
                else if (half) {
                    auto h = memory<std::uint16_t>(addr, load, static_cast<std::uint16_t>(value));
                    result = bits & 0x40 ? static_cast<std::int16_t>(h) : h;
                } else if (bits & (1 << 22))
                    result = memory<std::uint8_t>(addr, load, static_cast<std::uint8_t>(value));
                else
                    result = memory<std::uint32_t>(addr, load, value);
                if (load) {
                    if (rd == 15) {
                        exchange(result);
                        return;
                    }
                    regs[rd] = result;
                }
                break;
            }
            case opcode::multiple: {
                const unsigned mask = bits & 0xffff;
                const auto bytes = std::popcount(mask) * 4;
                const auto base = regs[rn];
                const bool up = bits & (1 << 23), pre = bits & (1 << 24), load = bits & (1 << 20);
                auto addr = (up ? base : base - bytes) + (up == pre ? 4 : 0);
                const auto updated = up ? base + bytes : base - bytes;
                if (bits & (1 << 21))
                    regs[rn] = updated;
                for (auto pending = mask; pending; pending &= pending - 1) {
                    const unsigned index = std::countr_zero(pending);
                    const auto value = memory<std::uint32_t>(addr, load, index == rn ? base : reg(index));
                    if (load) {
                        if (index == 15) {
                            exchange(value);
                            return;
                        }
                        regs[index] = value;
                    }
                    addr += 4;
                }
                break;
            }
            case opcode::empty:
            case opcode::undefined:
                stopped_ = true;
                exception_handler(exception_type_undefined_inst, pc);
                return;
            }
            regs[15] = next;
        }
    }
    std::unique_ptr<core> make_ekalynx_interpreter(exclusive_monitor* monitor) {
        return std::make_unique<interpreter>(monitor);
    }
}
