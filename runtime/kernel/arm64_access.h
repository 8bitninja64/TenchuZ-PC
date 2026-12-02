#pragma once
// Decoding the ARM64 load or store that faulted on guest MMIO (kernel/mmio_fault.cpp), the
// counterpart of the x86 mov decoder. Integer register loads and stores only: the immediate,
// unscaled, pre/post-indexed and register-offset forms of LDR/STR/LDRB/LDRH/LDRSB/LDRSH/LDRSW,
// and LDP/STP of 32- or 64-bit registers. SIMD/FP registers, exclusives and atomics are not
// emulated (the caller logs them). Pure: unit-tested in tools/test_arm64_access.cpp.
#include <cstdint>
#if defined(__aarch64__) && defined(__linux__)
#include <ucontext.h>
#endif

namespace tz::arm64 {

struct Access {
    unsigned size = 0;        // bytes per register: 1, 2, 4 or 8
    bool store = false;
    bool signExtend = false;  // LDRSB/LDRSH/LDRSW
    bool to64 = false;        // the destination is an X register (sign extension width)
    unsigned rt = 0;          // first register (31 = zero register)
    unsigned rt2 = 32;        // second register of a pair (32 = none)
    unsigned rn = 0;          // base register (31 = sp)
    bool writeback = false;   // pre- or post-indexed: rn += offset afterwards
    int64_t offset = 0;       // the writeback amount
};

inline int64_t signExtendBits(uint64_t value, unsigned bits) {
    const uint64_t sign = uint64_t(1) << (bits - 1);
    return int64_t((value ^ sign) - sign);
}

inline bool decode(uint32_t insn, Access& a) {
    a = {};
    a.rt = insn & 31;
    a.rn = (insn >> 5) & 31;
    // Load/store register: size 111 V 0x opc ..., V (bit 26) must be 0 (integer registers).
    if ((insn & 0x3F000000u) == 0x38000000u || (insn & 0x3F000000u) == 0x39000000u) {
        const unsigned size = insn >> 30, opc = (insn >> 22) & 3;
        a.size = 1u << size;
        if (opc == 0) {
            a.store = true;
        } else if (opc == 1) {
            a.to64 = size == 3;
        } else if (size == 3) {
            return false;  // PRFM (opc 2) or unallocated
        } else if (opc == 2) {
            a.signExtend = true;
            a.to64 = true;  // LDRSB/LDRSH/LDRSW Xt
        } else {           // opc 3
            if (size == 2) return false;
            a.signExtend = true;
            a.to64 = false;  // LDRSB/LDRSH Wt
        }
        if (((insn >> 24) & 1) == 1) return true;  // unsigned immediate: no writeback
        // bits 11:10: 00 unscaled (LDUR), 01 post-index, 10 register offset (with bit 21) or
        // unprivileged (without), 11 pre-index.
        const unsigned kind = (insn >> 10) & 3;
        const bool register21 = (insn >> 21) & 1;
        if (kind == 2) return register21;  // register offset: fine (LDTR forms are not generated)
        if (register21) return false;      // atomics (LDADD...) share the class
        if (kind == 1 || kind == 3) {
            a.writeback = true;
            a.offset = signExtendBits((insn >> 12) & 0x1FF, 9);
        }
        return true;
    }
    // Load/store pair: opc 101 V 0 xx L imm7 Rt2 Rn Rt, V = 0.
    if ((insn & 0x3E000000u) == 0x28000000u) {
        const unsigned opc = insn >> 30, mode = (insn >> 23) & 3;
        if (mode == 0) return false;  // no-allocate pair (LDNP): not generated
        if (opc == 3) return false;
        const bool load = (insn >> 22) & 1;
        if (opc == 1 && !load) return false;  // STGP
        a.size = opc == 2 ? 8 : 4;
        a.store = !load;
        a.signExtend = opc == 1;  // LDPSW
        a.to64 = opc != 0;
        a.rt2 = (insn >> 10) & 31;
        if (mode == 1 || mode == 3) {
            a.writeback = true;
            a.offset = signExtendBits((insn >> 15) & 0x7F, 7) * int64_t(opc == 2 ? 8 : 4);
        }
        return true;
    }
    return false;
}

#if defined(__aarch64__) && defined(__linux__)
// Whether a data abort was a write: the WnR bit (6) of the exception syndrome the kernel records in
// the signal frame (an esr_context among the __reserved records). Without one, the faulting
// instruction decides.
inline bool faultWasWrite(const mcontext_t& context) {
    // The signal frame's records (kernel ABI, arch/arm64 sigcontext.h): a header {magic, size} each,
    // ended by magic 0. ESR_MAGIC 0x45535201 carries the syndrome as a u64 after the header.
    struct Record {
        uint32_t magic, size;
    };
    const uint8_t* at = reinterpret_cast<const uint8_t*>(context.__reserved);
    const uint8_t* end = at + sizeof(context.__reserved);
    while (at + sizeof(Record) <= end) {
        Record head;
        __builtin_memcpy(&head, at, sizeof(head));
        if (!head.magic || head.size < sizeof(Record) || at + head.size > end) break;
        if (head.magic == 0x45535201u && head.size >= 16) {
            uint64_t esr;
            __builtin_memcpy(&esr, at + 8, sizeof(esr));
            return (esr >> 6) & 1;
        }
        at += head.size;
    }
    Access access;
    return decode(*reinterpret_cast<const uint32_t*>(context.pc), access) && access.store;
}
#endif

}  // namespace tz::arm64
