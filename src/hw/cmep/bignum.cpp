#include "hw/cmep/bignum.h"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <utility>

#include "crypto/crypto.h"

namespace vitaemu {

namespace {
constexpr Addr kBase = 0x108, kModulus = 0x400, kResult = 0x508;
constexpr Addr kControl = 0x800, kStatus = 0x804, kExponent = 0x808;
constexpr std::uint32_t kStart = 0x90000000;  // the only operation second_loader starts
constexpr std::uint32_t kBusy = 1u << 31, kNeedExponent = 1u << 26, kError = 1u << 25;

// Index of a word in an operand area, or -1.
int word_of(Addr offset, Addr area) {
    if (offset < area || offset >= area + 4 * Bignum::kMaxWords || ((offset - area) & 3))
        return -1;
    return static_cast<int>((offset - area) / 4);
}

// Words, least significant first, as a big-endian byte string.
Bytes to_bytes(const std::uint32_t* words, unsigned count) {
    Bytes be(4 * std::size_t{count});
    for (unsigned i = 0; i < count; i++) {
        const std::size_t at = be.size() - 4 * (std::size_t{i} + 1);
        be[at] = static_cast<std::uint8_t>(words[i] >> 24);
        be[at + 1] = static_cast<std::uint8_t>(words[i] >> 16);
        be[at + 2] = static_cast<std::uint8_t>(words[i] >> 8);
        be[at + 3] = static_cast<std::uint8_t>(words[i]);
    }
    return be;
}
}  // namespace

Bignum::Bignum(Diagnostics& diag) : diag_(diag) {}

void Bignum::take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<std::uint64_t()> clock_hz,
                       std::function<void()> alarm_set) {
    scheduler_ = &scheduler;
    now_ = std::move(now);
    clock_hz_ = std::move(clock_hz);
    alarm_set_ = std::move(alarm_set);
}

// As measured on a console (Research/wiki/secure-block-bignum.wiki): a multiplication for each
// bit of the exponent, from the highest that is set, and one more for each that is set.
std::uint64_t Bignum::clocks() const {
    std::uint64_t multiplications = 0;
    for (const std::uint32_t word : exponent_)
        multiplications += (multiplications ? 32 : std::bit_width(word)) + std::popcount(word);
    const std::uint64_t s = mod_words_;
    return multiplications * (2 * s * s + 22 * s + 18);
}

void Bignum::reset() {
    if (event_)
        scheduler_->cancel(std::exchange(event_, 0));
    base_.fill(0);
    modulus_.fill(0);
    result_.fill(0);
    exponent_.clear();
    mod_words_ = exp_words_ = result_words_ = 0;
    wants_exponent_ = error_ = false;
}

std::uint32_t Bignum::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (event_ && offset != kStatus)
        throw UnmappedOffset(name(), offset);  // what it works with, whatever the address
    if (offset == kStatus) {
        return (event_ ? kBusy : 0) | (wants_exponent_ ? kNeedExponent : 0) | (error_ ? kError : 0) |
               (std::uint32_t{result_words_} << 16);
    }
    if (const int i = word_of(offset, kResult); i >= 0 && static_cast<unsigned>(i) < result_words_)
        return result_[i];
    throw UnmappedOffset(name(), offset);
}

void Bignum::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || event_)
        throw UnmappedOffset(name(), offset);
    if (const int i = word_of(offset, kBase); i >= 0) {
        base_[i] = value;
        return;
    }
    // The modulus area ends where the result area begins.
    if (const int i = word_of(offset, kModulus); i >= 0 && offset < kResult) {
        modulus_[i] = value;
        return;
    }
    if (offset == kControl) {
        const std::uint32_t lengths = (0xFFu << 18) | (0x1FFu << 9);
        if ((value & ~lengths) != kStart)
            throw UnmappedOffset(name(), offset);
        mod_words_ = (value >> 18) & 0xFF;
        exp_words_ = (value >> 9) & 0x1FF;
        exponent_.clear();
        result_words_ = 0;
        error_ = mod_words_ == 0 || mod_words_ > kMaxWords || exp_words_ == 0;
        wants_exponent_ = !error_;
        return;
    }
    if (offset == kExponent && wants_exponent_) {
        exponent_.push_back(value);
        if (exponent_.size() < exp_words_)
            return;
        wants_exponent_ = false;
        if (!scheduler_) {
            finish();
            return;
        }
        const std::uint64_t hz = clock_hz_();
        const std::uint64_t n = clocks();
        constexpr Picoseconds kSecond = 1'000'000'000'000;
        const Picoseconds clock = scheduler_->now();
        const Picoseconds ends = now_() + n * (kSecond / hz) + n * (kSecond % hz) / hz;
        event_ = scheduler_->schedule(std::max(ends, clock) - clock, [this] {
            event_ = 0;
            finish();
        });
        alarm_set_();
        return;
    }
    throw UnmappedOffset(name(), offset);
}

void Bignum::finish() {
    Bytes exponent(4 * exponent_.size());
    for (std::size_t i = 0; i < exponent_.size(); i++) {  // most significant word first
        exponent[4 * i] = static_cast<std::uint8_t>(exponent_[i] >> 24);
        exponent[4 * i + 1] = static_cast<std::uint8_t>(exponent_[i] >> 16);
        exponent[4 * i + 2] = static_cast<std::uint8_t>(exponent_[i] >> 8);
        exponent[4 * i + 3] = static_cast<std::uint8_t>(exponent_[i]);
    }
    const Bytes base = to_bytes(base_.data(), mod_words_);
    const Bytes modulus = to_bytes(modulus_.data(), mod_words_);
    Bytes out;
    try {
        out = mod_exp(base, exponent, modulus);
    } catch (const std::invalid_argument&) {
        error_ = true;  // a modulus the unit cannot work with
        return;
    }
    for (unsigned i = 0; i < mod_words_; i++) {
        const std::size_t at = out.size() - 4 * (std::size_t{i} + 1);
        result_[i] = (std::uint32_t{out[at]} << 24) | (std::uint32_t{out[at + 1]} << 16) |
                     (std::uint32_t{out[at + 2]} << 8) | out[at + 3];
    }
    result_words_ = mod_words_;
    operations_++;
    diag_.payload(Channel::Event, "bignum modular exponentiation", 4 * std::size_t{mod_words_});
    if (on_operation)
        on_operation(base, exponent, modulus, out);
    if (on_done)
        on_done();
}

}  // namespace vitaemu
