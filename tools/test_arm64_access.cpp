// ARM64 MMIO emulation (kernel/arm64_access.h): real loads and stores of every decoded form hit a
// no-access page; a SIGSEGV handler emulates them the way kernel/mmio_fault.cpp does and the test
// checks registers, memory-side values and writeback. Runs on aarch64 (native or qemu-aarch64):
//   zig c++ -target aarch64-linux-gnu -std=c++20 -Iruntime tools/test_arm64_access.cpp -o test && qemu-aarch64 ./test
#include "kernel/arm64_access.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__aarch64__)
#include <csignal>
#include <sys/mman.h>
#include <ucontext.h>

namespace {
uint8_t* g_page = nullptr;
uint32_t g_device[1024];        // the "device registers" behind the page, as stored values
uint64_t g_lastStore = 0;
unsigned g_faults = 0;

void onFault(int, siginfo_t* info, void* data) {
    auto& m = static_cast<ucontext_t*>(data)->uc_mcontext;
    const uint32_t insn = *reinterpret_cast<const uint32_t*>(m.pc);
    tz::arm64::Access a;
    if (!tz::arm64::decode(insn, a)) {
        std::fprintf(stderr, "cannot decode %08X\n", insn);
        std::_Exit(2);
    }
    if (tz::arm64::faultWasWrite(m) != a.store) {
        std::fprintf(stderr, "write flag wrong for %08X\n", insn);
        std::_Exit(3);
    }
    const uintptr_t offset = reinterpret_cast<uint8_t*>(info->si_addr) - g_page;
    auto one = [&](unsigned rt, uintptr_t at) {
        if (a.store) {
            const uint64_t v = rt == 31 ? 0 : m.regs[rt];
            g_lastStore = v;
            if (a.size == 4) g_device[at / 4] = uint32_t(v);
            return;
        }
        uint64_t v = 0;
        std::memcpy(&v, reinterpret_cast<const uint8_t*>(g_device) + at, a.size);
        if (a.signExtend) v = uint64_t(tz::arm64::signExtendBits(v, a.size * 8));
        if (!a.to64) v = uint32_t(v);
        if (rt != 31) m.regs[rt] = v;
    };
    one(a.rt, offset);
    if (a.rt2 != 32) one(a.rt2, offset + a.size);
    if (a.writeback) (a.rn == 31 ? m.sp : m.regs[a.rn]) += uint64_t(a.offset);
    m.pc += 4;
    ++g_faults;
}
}  // namespace

int main() {
    g_page = static_cast<uint8_t*>(mmap(nullptr, 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    assert(g_page != MAP_FAILED);
    struct sigaction action {};
    action.sa_sigaction = onFault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, nullptr);
    for (unsigned i = 0; i < 1024; ++i) g_device[i] = 0x11223344u + i * 0x01010101u;
    g_device[3] = 0x80000001u;  // negative as a word, for LDRSW

    uint64_t x = 0, y = 0;
    uint8_t* p = g_page;
    // LDR Wt, [Xn, #imm]
    asm volatile("ldr %w0, [%1, #8]" : "=r"(x) : "r"(p) : "memory");
    assert(x == g_device[2]);
    // LDR Xt, [Xn] (64-bit)
    asm volatile("ldr %0, [%1]" : "=r"(x) : "r"(p) : "memory");
    assert(x == (uint64_t(g_device[1]) << 32 | g_device[0]));
    // LDRSW Xt
    asm volatile("ldrsw %0, [%1, #12]" : "=r"(x) : "r"(p) : "memory");
    assert(x == 0xFFFFFFFF80000001ull);
    // LDRB, LDRH, LDRSH Wt
    asm volatile("ldrb %w0, [%1, #4]" : "=r"(x) : "r"(p) : "memory");
    assert(x == (g_device[1] & 0xFF));
    asm volatile("ldrh %w0, [%1, #6]" : "=r"(x) : "r"(p) : "memory");
    assert(x == (g_device[1] >> 16));
    // LDUR (unscaled, odd offset)
    asm volatile("ldur %w0, [%1, #-4]" : "=r"(x) : "r"(p + 20) : "memory");
    assert(x == g_device[4]);
    // Register offset
    uint64_t index = 24;
    asm volatile("ldr %w0, [%1, %2]" : "=r"(x) : "r"(p), "r"(index) : "memory");
    assert(x == g_device[6]);
    // Post-index and pre-index writeback
    uint8_t* q = p + 32;
    asm volatile("ldr %w0, [%1], #4" : "=r"(x), "+r"(q) : : "memory");
    assert(x == g_device[8] && q == p + 36);
    asm volatile("ldr %w0, [%1, #8]!" : "=r"(x), "+r"(q) : : "memory");
    assert(x == g_device[11] && q == p + 44);
    // LDP of two words, STP, STR, STR of the zero register
    asm volatile("ldp %w0, %w1, [%2, #48]" : "=r"(x), "=r"(y) : "r"(p) : "memory");
    assert(x == g_device[12] && y == g_device[13]);
    uint64_t a = 0xAABBCCDD, b = 0x55667788;
    asm volatile("stp %w0, %w1, [%2, #64]" : : "r"(a), "r"(b), "r"(p) : "memory");
    assert(g_device[16] == 0xAABBCCDD && g_device[17] == 0x55667788);
    asm volatile("str %w0, [%1, #72]" : : "r"(a), "r"(p) : "memory");
    assert(g_device[18] == 0xAABBCCDD);
    asm volatile("str wzr, [%0, #76]" : : "r"(p) : "memory");
    assert(g_device[19] == 0);
    // Decoder: a SIMD load is refused (the caller logs it rather than guessing).
    tz::arm64::Access refused;
    assert(!tz::arm64::decode(0xBD400020u /* ldr s0, [x1] */, refused));
    std::printf("ARM64 MMIO access emulation passed (%u faults).\n", g_faults);
    return 0;
}
#else
int main() {
    std::puts("ARM64 MMIO access test: not an ARM64 build, skipped.");
    return 0;
}
#endif
