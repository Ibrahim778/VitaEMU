#include "cpu/jit/code_memory.h"

#include <new>
#include <stdexcept>

#include "cpu/jit/x64_emitter.h"

#if defined(_WIN32) && defined(_M_X64)
#include <windows.h>

namespace vitaemu {
namespace {
using x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rsp, x64::rbp, x64::rsi, x64::rdi, x64::r8, x64::r12, x64::r13,
    x64::r14, x64::r15;
using x64::Reg, x64::Xmm, x64::Mem, x64::Alu, x64::Emitter;
constexpr Reg kSaved[] = {rbx, rbp, rsi, rdi, r12, r13, r14, r15};
constexpr unsigned kVectors = 10;                    // xmm6 to xmm15
constexpr unsigned kFrame = 32 + 16 * kVectors + 8;  // room for four arguments, the vectors, and to a multiple of 16

// What the operating system wants to know of a frame (UNWIND_INFO).
struct Unwind {
    std::uint8_t version = 1, prologue = 0, codes = 0, frame = 0;
    struct Code {
        std::uint8_t offset, what;
    } code[40]{};
    void add(std::uint8_t offset, unsigned op, unsigned info) {
        code[codes++] = {offset, static_cast<std::uint8_t>(op | info << 4)};
    }
    void add(std::uint16_t number) { std::memcpy(&code[codes++], &number, 2); }
};
}  // namespace

bool CodeMemory::possible() { return true; }

CodeMemory::CodeMemory(std::size_t size)
    : base_(static_cast<std::uint8_t*>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))),
      size_(size) {
    if (!base_)
        throw std::bad_alloc();
    // enter(rcx, rdx, r8): where each instruction ends is noted, as the table wants it, the last one first.
    Emitter e(base_ + 512, base_ + size);
    const std::uint8_t* const entry = e.here();
    std::uint8_t pushed[8];
    std::uint8_t saved[kVectors];
    for (unsigned n = 0; n < 8; n++) {
        e.push(kSaved[n]);
        pushed[n] = static_cast<std::uint8_t>(e.here() - entry);
    }
    e.alu64(Alu::Sub, rsp, static_cast<std::int32_t>(kFrame));
    const auto frame = static_cast<std::uint8_t>(e.here() - entry);
    for (unsigned n = 0; n < kVectors; n++) {
        e.vector(0, 0x0F29, static_cast<Xmm>(6 + n), Mem{rsp, static_cast<std::int32_t>(32 + 16 * n)});  // movaps
        saved[n] = static_cast<std::uint8_t>(e.here() - entry);
    }
    Unwind u;
    u.prologue = static_cast<std::uint8_t>(e.here() - entry);
    for (unsigned n = kVectors; n-- > 0;) {
        u.add(saved[n], 8, 6 + n);  // UWOP_SAVE_XMM128
        u.add(static_cast<std::uint16_t>((32 + 16 * n) / 16));
    }
    u.add(frame, 1, 0);  // UWOP_ALLOC_LARGE
    u.add(static_cast<std::uint16_t>(kFrame / 8));
    for (unsigned n = 8; n-- > 0;)
        u.add(pushed[n], 0, kSaved[n]);  // UWOP_PUSH_NONVOL
    e.mov64(rbx, rcx);
    e.mov64(r15, rdx);
    e.jump(r8);
    e.align(16);
    leave_ = e.here();
    e.shift64(x64::Shift::Shl, r15, 32);
    e.lea(rax, Mem{rax});  // its upper half becomes 0
    e.alu64(Alu::Or, rax, r15);
    for (unsigned n = 0; n < kVectors; n++)
        e.vector(0, 0x0F28, static_cast<Xmm>(6 + n), Mem{rsp, static_cast<std::int32_t>(32 + 16 * n)});
    e.alu64(Alu::Add, rsp, static_cast<std::int32_t>(kFrame));
    for (unsigned n = 8; n-- > 0;)
        e.pop(kSaved[n]);
    e.ret();
    e.align(64);
    first_ = e.here();

    auto* const table = reinterpret_cast<RUNTIME_FUNCTION*>(base_);
    std::memcpy(base_ + 64, &u, sizeof u);
    table->BeginAddress = static_cast<DWORD>(entry - base_);
    table->EndAddress = static_cast<DWORD>(size);
    table->UnwindData = 64;
    if (RtlAddFunctionTable(table, 1, reinterpret_cast<DWORD64>(base_)))
        table_ = table;
}

CodeMemory::~CodeMemory() {
    if (table_)
        RtlDeleteFunctionTable(static_cast<RUNTIME_FUNCTION*>(table_));
    VirtualFree(base_, 0, MEM_RELEASE);
}

CodeMemory::Out CodeMemory::enter(void* rbx, std::uint64_t r15, const std::uint8_t* code) const {
    using Entry = std::uint64_t (*)(void*, std::uint64_t, const std::uint8_t*);
    const std::uint64_t out = reinterpret_cast<Entry>(base_ + 512)(rbx, r15, code);
    return {static_cast<std::uint32_t>(out), static_cast<std::uint32_t>(out >> 32)};
}

}  // namespace vitaemu
#else

namespace vitaemu {
bool CodeMemory::possible() { return false; }
CodeMemory::CodeMemory(std::size_t) { throw std::runtime_error("translated code cannot run here"); }
CodeMemory::~CodeMemory() = default;
CodeMemory::Out CodeMemory::enter(void*, std::uint64_t, const std::uint8_t*) const { return {}; }
}  // namespace vitaemu
#endif
