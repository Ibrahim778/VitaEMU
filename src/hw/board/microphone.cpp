#include "hw/board/microphone.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace vitaemu {

namespace {
std::uint32_t number(ByteSpan b, std::size_t at, unsigned bytes) {
    std::uint32_t v = 0;
    for (unsigned n = 0; n < bytes; n++)
        v |= static_cast<std::uint32_t>(b[at + n]) << 8 * n;
    return v;
}

bool says(ByteSpan b, std::size_t at, const char* four) {
    return std::equal(four, four + 4, b.begin() + static_cast<std::ptrdiff_t>(at),
                      [](char c, std::uint8_t byte) { return static_cast<std::uint8_t>(c) == byte; });
}

[[noreturn]] void refuse(const std::string& why) { throw std::runtime_error("the microphone's WAV file: " + why); }
}  // namespace

Microphone::Microphone(ByteSpan wav) {
    if (wav.size() < 12 || !says(wav, 0, "RIFF") || !says(wav, 8, "WAVE"))
        refuse("it is not one");
    unsigned channels = 0;
    for (std::size_t at = 12; at + 8 <= wav.size();) {
        const std::size_t begins = at + 8;
        const std::size_t size = number(wav, at + 4, 4);
        const std::size_t rest = wav.size() - begins;
        if (says(wav, at, "fmt ")) {
            if (size < 16 || size > rest)
                refuse("its format is cut off");
            const std::uint32_t kind = number(wav, begins, 2);
            const bool pcm = kind == 1 || (kind == 0xFFFE && size >= 26 && number(wav, begins + 24, 2) == 1);
            channels = number(wav, begins + 2, 2);
            rate_ = number(wav, begins + 4, 4);
            if (!pcm || number(wav, begins + 14, 2) != 16)
                refuse("only PCM of 16 bits is read");
            if (channels < 1 || channels > 8 || rate_ < 8'000 || rate_ > 192'000)
                refuse("only 1 to 8 channels at 8,000 to 192,000 a second are read");
        } else if (says(wav, at, "data")) {
            if (!channels)
                refuse("its sound comes before its format");
            // A file that was not finished has a size past its end.
            samples_.resize(std::min(size, rest) / (2 * channels));
            for (std::size_t i = 0; i < samples_.size(); i++) {
                std::int32_t sum = 0;
                for (unsigned c = 0; c < channels; c++)
                    sum += static_cast<std::int16_t>(number(wav, begins + 2 * (i * channels + c), 2));
                samples_[i] = static_cast<std::int16_t>(sum / static_cast<std::int32_t>(channels));
            }
            return;
        }
        if (size > rest)
            break;
        at = begins + size + (size & 1);
    }
    refuse("there is no sound in it");
}

std::int16_t Microphone::at(Picoseconds time) const {
    constexpr std::uint64_t kSecond = 1'000'000'000'000;
    const std::uint64_t part = time % kSecond * rate_;
    const std::uint64_t place = time / kSecond * rate_ + part / kSecond;
    if (place >= samples_.size())
        return 0;
    const std::int64_t here = samples_[place];
    const std::int64_t next = place + 1 < samples_.size() ? samples_[place + 1] : 0;
    const auto between = static_cast<std::int64_t>(part % kSecond / 1'000'000);  // of a million
    return static_cast<std::int16_t>(here + (next - here) * between / 1'000'000);
}

}  // namespace vitaemu
