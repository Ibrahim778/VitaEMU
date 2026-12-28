#include "machine/network_drivers.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace vitaemu {
namespace {

constexpr int kAny = -1;  // a call: where it goes differs
constexpr std::uint8_t kNop[2] = {0x00, 0xBF};

// The code from `mov r5, r0`, which keeps the board's number, to the jump, which is its last two bytes.
// SMSC's: is it a shop console? cbz past the jump; ands.w r3, r5, #0x80; beq to the end.
constexpr std::array<int, 14> kSmsc = {0x05, 0x46, kAny, kAny, kAny, kAny, 0x10,
                                       0xB1, 0x15, 0xF0, 0x80, 0x03, 0x56, 0xD0};
// Realtek's: is it a shop console? cbz past the jump; is it a handheld? cmp r0, #0; bne to the end.
constexpr std::array<int, 16> kRealtek = {0x05, 0x46, kAny, kAny, kAny, kAny, 0x18, 0xB1,
                                          kAny, kAny, kAny, kAny, 0x00, 0x28, 0x5D, 0xD1};

template <std::size_t kSize>
bool stands(std::span<const std::uint8_t> at, const std::array<int, kSize>& code) {
    return at.size() >= kSize &&
           std::ranges::equal(at.first(kSize), code, [](int is, int needed) { return needed == kAny || is == needed; });
}

// The length of the code that stands there, 0 if it is neither of them.
std::size_t code_at(std::span<const std::uint8_t> at) {
    if (stands(at, kSmsc))
        return kSmsc.size();
    return stands(at, kRealtek) ? kRealtek.size() : 0;
}

}  // namespace

std::vector<std::size_t> let_network_drivers_stay(std::span<std::uint8_t> memory) {
    std::vector<std::size_t> all;
    for (std::size_t at = 0; at + kSmsc.size() <= memory.size(); at += 2) {
        if (memory[at] != 0x05 || memory[at + 1] != 0x46)
            continue;
        const std::size_t size = code_at(memory.subspan(at));
        if (!size)
            continue;
        std::memcpy(&memory[at + size - 2], kNop, 2);
        all.push_back(at + size - 2);
    }
    return all;
}

}  // namespace vitaemu
