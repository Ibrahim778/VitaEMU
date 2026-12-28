// Host memory for translated code, and the way into it and out again.
//
// All of it runs in one frame, which enter() makes: rbx is what the first argument was, r15 the
// second; r15's lower half comes back. The frame has room for the arguments of the functions that
// translated code calls, and the operating system knows its shape, so exceptions and stack walks
// go through it. (On ARM64 these registers are others: arm64_emitter.h.)
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vitaemu {

class CodeMemory {
public:
    // Whether translated code can run here at all: 64-bit x86 under Windows, or ARM64 under macOS.
    static bool possible();

    explicit CodeMemory(std::size_t size);  // throws std::bad_alloc
    ~CodeMemory();
    CodeMemory(const CodeMemory&) = delete;
    CodeMemory& operator=(const CodeMemory&) = delete;
    CodeMemory(CodeMemory&&) = delete;
    CodeMemory& operator=(CodeMemory&&) = delete;

    std::uint8_t* begin() const { return first_; }  // after what enter() and leave() need
    std::uint8_t* end() const { return base_ + size_; }
    // The same place in here to write to, for a change to what was translated.
    std::uint8_t* writable(const std::uint8_t* at) const { return base_ + (at - base_); }

    struct Out {
        std::uint32_t why, left;  // eax, r15d
    };
    Out enter(void* rbx, std::uint64_t r15, const std::uint8_t* code) const;
    const std::uint8_t* leave() const { return leave_; }  // where translated code jumps to be done; eax is why

private:
    std::uint8_t* base_ = nullptr;
    std::size_t size_ = 0;
    std::uint8_t *first_ = nullptr, *leave_ = nullptr;
    void* table_ = nullptr;
    std::vector<std::uint8_t> shape_;  // of the frame, where it is not in the memory itself
};

}  // namespace vitaemu
