#include "machine/card_check.h"

#include <array>
#include <cstring>

namespace vitaemu {
namespace {

constexpr std::array<std::uint8_t, 4> kEntry = {0x2D, 0xE9, 0xF0, 0x4F};   // push.w {r4-r11, lr}
constexpr std::array<std::uint8_t, 4> kReturn = {0x00, 0x20, 0x70, 0x47};  // movs r0, #0; bx lr
// It sends the card the commands 0x48, 0x49 and 0x4A, the first two with 32 and 64 bytes.
constexpr std::array<std::uint8_t, 4> kChallenge = {0x48, 0x21, 0x20, 0x22}, kAnswer = {0x49, 0x21, 0x40, 0x22};
constexpr std::array<std::uint8_t, 2> kProof = {0x4A, 0x21};
constexpr std::size_t kChallengeAt = 0x64, kAnswerAt = 0x80, kProofAt = 0x150, kSize = kProofAt + kProof.size();

}  // namespace

std::vector<std::size_t> skip_card_check(std::span<std::uint8_t> memory) {
    std::uint32_t challenge = 0;
    std::memcpy(&challenge, kChallenge.data(), 4);
    std::vector<std::size_t> found;
    for (std::size_t at = 0; at + kSize <= memory.size(); at += 4) {
        std::uint8_t* const code = memory.data() + at;
        std::uint32_t word = 0;
        std::memcpy(&word, code + kChallengeAt, 4);
        const auto has = [&](std::size_t where, const auto& bytes) {
            return !std::memcmp(code + where, bytes.data(), bytes.size());
        };
        if (word != challenge || !has(kAnswerAt, kAnswer) || !has(kProofAt, kProof) ||
            !(has(0, kEntry) || has(0, kReturn)))
            continue;
        std::memcpy(code, kReturn.data(), kReturn.size());
        found.push_back(at);
    }
    return found;
}

}  // namespace vitaemu
