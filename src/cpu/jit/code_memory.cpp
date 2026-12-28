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
#elif defined(__APPLE__) && defined(__aarch64__)
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>

#include <atomic>

extern "C" void __register_frame(const void*);
extern "C" void __deregister_frame(const void*);

namespace vitaemu {
namespace {
// No memory of a Mac's can be written and run at once. So the same memory is there twice: to be run, and this far
// behind it to be written.
constexpr std::size_t kApart = 1u << 28;
std::atomic<std::uint8_t*> memories[256];
constexpr std::int32_t kSaved = 160, kStack = 1024;

void put(std::vector<std::uint8_t>& to, const void* from, std::size_t size) {
    const auto* const p = static_cast<const std::uint8_t*>(from);
    to.insert(to.end(), p, p + size);
}
void finish(std::vector<std::uint8_t>& to, std::size_t begin) {  // a multiple of 8, and its length before it
    while ((to.size() - begin) % 8)
        to.push_back(0);
    const auto size = static_cast<std::uint32_t>(to.size() - begin - 4);
    std::memcpy(to.data() + begin, &size, 4);
}
}  // namespace

namespace x64::arm64 {
std::ptrdiff_t written_at(const std::uint8_t* code) {
    for (const auto& memory : memories) {
        const std::uint8_t* const base = memory.load(std::memory_order_acquire);
        if (base && code >= base && code < base + kApart)
            return kApart;
    }
    return 0;
}
void changed(const std::uint8_t* from, const std::uint8_t* to) {
    sys_dcache_flush(const_cast<std::uint8_t*>(from) + kApart, static_cast<std::size_t>(to - from));
    sys_icache_invalidate(const_cast<std::uint8_t*>(from), static_cast<std::size_t>(to - from));
}
}  // namespace x64::arm64

bool CodeMemory::possible() { return true; }

CodeMemory::CodeMemory(std::size_t size) : size_((size + 0x3FFF) & ~std::size_t{0x3FFF}) {
    if (size_ > kApart)
        throw std::bad_alloc();
    void* const room = mmap(nullptr, 2 * kApart, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (room == MAP_FAILED)
        throw std::bad_alloc();
    base_ = static_cast<std::uint8_t*>(room);
    const auto give_up = [&] {
        munmap(room, 2 * kApart);
        throw std::bad_alloc();
    };
    if (mmap(base_ + kApart, size_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
        give_up();
    auto at = reinterpret_cast<mach_vm_address_t>(base_);
    vm_prot_t now;
    vm_prot_t most;
    if (mach_vm_remap(mach_task_self(), &at, size_, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                      at + kApart, false, &now, &most, VM_INHERIT_NONE) != KERN_SUCCESS ||
        mprotect(base_, size_, PROT_READ | PROT_EXEC) != 0)
        give_up();
    bool noted = false;
    for (auto& memory : memories) {
        std::uint8_t* nobody = nullptr;
        if ((noted = memory.compare_exchange_strong(nobody, base_)))
            break;
    }
    if (!noted)
        give_up();

    // enter(x0, x1, x2), and what gives everything back. The frame is found from x29.
    const auto pair = [](std::uint32_t code, unsigned first, unsigned second, unsigned at_) {
        return code | (at_ / 8) << 15 | second << 10 | 31u << 5 | first;
    };
    std::vector<std::uint32_t> in;
    std::vector<std::uint32_t> out;
    in.push_back(0xA9800000 | ((0u - kSaved / 8) & 0x7F) << 15 | 30u << 10 | 31u << 5 |
                 29);  // stp x29, x30, [sp, #-kSaved]!
    for (unsigned n = 0; n < 9; n++) {
        const unsigned r = n < 5 ? 19 + 2 * n : 8 + 2 * (n - 5);
        const unsigned where = 16 + 16 * n;
        in.push_back(pair(n < 5 ? 0xA9000000 : 0x6D000000, r, r + 1, where));   // stp
        out.push_back(pair(n < 5 ? 0xA9400000 : 0x6D400000, r, r + 1, where));  // ldp
    }
    in.insert(in.end(), {0x910003FD,                                             // mov x29, sp
                         0xD10003FF | static_cast<std::uint32_t>(kStack) << 10,  // sub sp, sp, #kStack
                         0xAA1D03FB,                                             // mov x27, x29
                         0xAA0003F3,                                             // mov x19, x0
                         0xAA0103FA,                                             // mov x26, x1
                         0xD61F0040});                                           // br x2
    out.insert(out.begin(), {0x2A0803E0,                                         // mov w0, w8
                             0xAA1A8000,                                         // orr x0, x0, x26, lsl #32
                             0x910003BF});                                       // mov sp, x29
    out.push_back(0xA8C00000 | static_cast<std::uint32_t>(kSaved / 8) << 15 | 30u << 10 | 31u << 5 |
                  29);  // ldp x29, x30, [sp], #kSaved
    out.push_back(0xD65F03C0);
    std::memcpy(base_ + kApart, in.data(), 4 * in.size());
    leave_ = base_ + 128;
    std::memcpy(leave_ + kApart, out.data(), 4 * out.size());
    first_ = base_ + 256;
    x64::arm64::changed(base_, first_);

    // What a stack walk wants to know (DWARF's call frame information).
    const std::uint32_t zero = 0;
    put(shape_, &zero, 4);  // the length
    put(shape_, &zero, 4);
    const std::uint8_t common[] = {1, 'z', 'R', 0, 1, 0x78, 30, 1, 0, 0x0C, 29, (kSaved & 0x7F) | 0x80, kSaved >> 7};
    put(shape_, common, sizeof common);
    const auto kept = [&](unsigned r, unsigned at_) {
        const auto n = static_cast<std::uint8_t>((kSaved - at_) / 8);
        if (r < 64) {
            shape_.push_back(static_cast<std::uint8_t>(0x80 | r));
        } else {
            shape_.insert(shape_.end(), {0x05, static_cast<std::uint8_t>(r)});
        }
        shape_.push_back(n);
    };
    kept(29, 0);
    kept(30, 8);
    for (unsigned n = 0; n < 9; n++) {
        for (unsigned half = 0; half < 2; half++)
            kept((n < 5 ? 19 + 2 * n : 72 + 2 * (n - 5)) + half, 16 + 16 * n + 8 * half);
    }
    finish(shape_, 0);
    const std::size_t entry = shape_.size();
    put(shape_, &zero, 4);
    const auto back = static_cast<std::uint32_t>(entry + 4);
    put(shape_, &back, 4);
    const std::uint64_t range[] = {reinterpret_cast<std::uint64_t>(base_), size_};
    put(shape_, range, sizeof range);
    shape_.push_back(0);
    finish(shape_, entry);
    table_ = shape_.data() + entry;
    __register_frame(table_);
}

CodeMemory::~CodeMemory() {
    __deregister_frame(table_);
    for (auto& memory : memories) {
        std::uint8_t* mine = base_;
        if (memory.compare_exchange_strong(mine, nullptr))
            break;
    }
    munmap(base_, 2 * kApart);
}

CodeMemory::Out CodeMemory::enter(void* rbx, std::uint64_t r15, const std::uint8_t* code) const {
    using Entry = std::uint64_t (*)(void*, std::uint64_t, const std::uint8_t*);
    const std::uint64_t out = reinterpret_cast<Entry>(base_)(rbx, r15, code);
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
