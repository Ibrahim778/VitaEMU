#include "hw/syscon/k0r_interrupt_unit.h"

#include <bit>
#include <stdexcept>

namespace vitaemu {
namespace {

constexpr std::uint32_t kIf[] = {0xFFFE0, 0xFFFE2, 0xFFFD0}, kMk[] = {0xFFFE4, 0xFFFE6, 0xFFFD4};
constexpr std::uint32_t kPr0[] = {0xFFFE8, 0xFFFEA, 0xFFFD8}, kPr1[] = {0xFFFEC, 0xFFFEE, 0xFFFDC};
constexpr std::uint32_t kEgp0 = 0xFFF38, kEgn0 = 0xFFF39, kEgp1 = 0xFFF3A, kEgn1 = 0xFFF3B;

}  // namespace

K0rInterruptUnit::K0rInterruptUnit(K0rRegisters& registers, const std::function<void()>& hold) : registers_(registers) {
    static constexpr const char* kNames[4][kWords] = {
        {"IF0", "IF1", "IF2"}, {"MK0", "MK1", "MK2"}, {"PR00", "PR01", "PR02"}, {"PR10", "PR11", "PR12"}};
    const std::uint32_t* const addresses[4] = {kIf, kMk, kPr0, kPr1};
    for (unsigned kind = 0; kind < 4; ++kind) {
        for (unsigned word = 0; word < kWords; ++word) {
            registers_.add(addresses[kind][word], {.name = kNames[kind][word],
                                                   .size = 2,
                                                   .reset = static_cast<std::uint16_t>(kind ? 0xFFFF : 0),
                                                   .write = [hold](std::uint16_t, std::uint16_t) { hold(); }});
        }
    }
    for (unsigned word = 0; word < kWords; ++word) {
        requests_[word] = &registers_.stored(kIf[word]);
        masks_[word] = &registers_.stored(kMk[word]);
        levels_low_[word] = &registers_.stored(kPr0[word]);
        levels_high_[word] = &registers_.stored(kPr1[word]);
    }
    registers_.add(kEgp0, {.name = "EGP0"});
    registers_.add(kEgn0, {.name = "EGN0"});
    registers_.add(kEgp1, {.name = "EGP1"});
    registers_.add(kEgn1, {.name = "EGN1"});
}

unsigned K0rInterruptUnit::bit_of(std::uint16_t vector) {
    if (vector < 4 || vector >= 4 + 2 * 16 * kWords || vector & 1)
        throw std::logic_error("K0rInterruptUnit: no such vector");
    return (vector - 4u) / 2;
}

void K0rInterruptUnit::request(std::uint16_t vector) {
    const unsigned bit = bit_of(vector);
    registers_.set(kIf[bit / 16], static_cast<std::uint16_t>(registers_.value(kIf[bit / 16]) | 1u << bit % 16));
}

void K0rInterruptUnit::accept(std::uint16_t vector) {
    const unsigned bit = bit_of(vector);
    registers_.set(kIf[bit / 16], static_cast<std::uint16_t>(registers_.value(kIf[bit / 16]) & ~(1u << bit % 16)));
}

void K0rInterruptUnit::pin_edge(unsigned intp, bool rising) {
    if (intp == 13) {
        if (registers_.value(rising ? kEgp1 : kEgn1) >> 5 & 1)
            request(0x22);
        return;
    }
    if (intp > 5)
        throw std::logic_error("K0rInterruptUnit: only INTP0 to INTP5 and INTP13 are known");
    if (registers_.value(rising ? kEgp0 : kEgn0) >> intp & 1)
        request(static_cast<std::uint16_t>(8 + 2 * intp));
}

std::uint16_t K0rInterruptUnit::waiting(unsigned word) const {
    return static_cast<std::uint16_t>(*requests_[word] & ~*masks_[word]);
}

bool K0rInterruptUnit::pending() const { return waiting(0) || waiting(1) || waiting(2); }

std::optional<K0rInterrupt> K0rInterruptUnit::highest() const {
    std::optional<K0rInterrupt> best;
    for (unsigned word = 0; word < kWords; ++word) {
        for (std::uint16_t left = waiting(word); left; left &= left - 1) {
            const auto bit = static_cast<unsigned>(std::countr_zero(left));
            const unsigned level = (*levels_high_[word] >> bit & 1u) << 1 | (*levels_low_[word] >> bit & 1u);
            if (!best || level < best->level)
                best = K0rInterrupt{static_cast<std::uint16_t>(4 + 2 * (16 * word + bit)), level};
        }
    }
    return best;
}

}  // namespace vitaemu
