#pragma once
// Access faults in guest memory (write-watched pages, MMIO), on both platforms: a Windows
// vectored exception handler or a Linux SIGSEGV/SIGBUS handler builds an Info and asks the
// registered handlers in order; the first that returns true resumes the thread (registers and
// pc as it left them). Unhandled faults go on to the next handler (the crash reporter).
#include <cstdint>

namespace tz::fault {

struct Info {
    uintptr_t address;   // faulting host address
    bool write;          // the access was a write
    // x86-64: rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8-r15 (x86 encoding order), 16 used.
    // ARM64: x0-x30 and sp (index 31; register number 31 in a load/store's Rt is the zero register).
    uint64_t* regs[32];
    uint64_t* pc;        // rip / pc: the faulting instruction; handlers move it past what they emulate
};
using Handler = bool (*)(Info& info);

// Handlers live for the whole process; at most 8.
void addHandler(Handler handler);

}  // namespace tz::fault
