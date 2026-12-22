## Contents

This folder contains code with can instantiate multiple CPU emulator kinds.

- Supports: Dynarmic, R12L1 and Dyncom.
- Removed: Unicorn **(But thanks a lot!)**

## Notice about some backends

### Dyncom

Dyncom is a CPU interperter modified from SkyEye interpreter and with added ARMv6K support from Citra team. It is brought to here for debugging purposes. The license of all files still remains from Citra team, under **GPLv2**.

The version here contains some fixes:
- ADD/SUB PC should not use aligned by word address. Address should be kept sane.
- ADR instructions that got translated to ADD/SUB are now detected, and the execute process will aligned current PC by word unit.
- System calls should also reload NZCVT flags.

### R12L1

**R**ecompiler for **12L1** (EKA2L1), is an ARM to ARM translator, with only 32-bit guest support intended.

Please note that the emulator took the decoder design and revised the validation of instructions a lot from **Dynarmic**. License will be added consequencely, or immediately under strict requests.

The emulator does mostly direct instruction translation, with managing register allocation only for GPR registers and directly use the VFP/NEON register banks with read/write tracking.

## Dynarmic A32 translation notes

The kernel reports the text of every code segment loaded in the current process as read-only memory (`kernel_system::is_read_only_code`), so Dynarmic folds immediate-address reads from it at translation time. ARMv6 code without MOVW/MOVT loads most constants from literal pools, and each such read would otherwise walk the page table. The ranges are rebuilt after any code segment attach, detach or destruction. Every folded read is also registered as its own block range, so invalidating that memory retires the block. Code chunks created by the guest (for example a JIT arena) are never folded, because a program may keep mutable data there and read it without an instruction memory barrier.

ARM `B<cond>` ends its block with a two-way `If` terminal, as Thumb `B<cond>` already did. The generic path ended the block before the branch and translated the branch as a separate one-instruction conditional block.

A predicated ARM data-processing instruction that sets no flags, does not write PC and is neither a multiply, an extra load/store nor in the MRS/MSR/MOVW/MOVT space stays in the current block: its result is computed unconditionally and written back through a conditional select (`IREmitter::register_predicate`). Loads, stores, flag setters and PC writes keep the generic conditional-block path. Each block boundary flushes guest registers and flags to the JIT state, so this mainly removes short conditional blocks from compiler-generated and runtime-generated ARMv6 code.
