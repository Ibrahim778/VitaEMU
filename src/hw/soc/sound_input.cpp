#include "hw/soc/sound_input.h"

#include <algorithm>

namespace vitaemu {

namespace {
constexpr std::uint64_t kRate = 48'000, kSecond = 1'000'000'000'000;
}

void SoundInput::passes(Addr from, Addr to, Picoseconds began, Picoseconds ends) {
    if (to != kMixerIn)
        return;
    if (from != kPort) {
        fed_until_ = std::min(fed_until_, began);
        return;
    }
    if (!port_on || !port_on())
        return diag_.stop("unknown sound transfer", "mixer 2 waits for I2S port 1, which is off");
    if (began > fed_until_)
        fed_from_ = began;
    fed_until_ = ends;
}

Bytes SoundInput::taken(Addr from, Picoseconds began, std::size_t size) const {
    Bytes out(size);
    const std::uint64_t frames = size / 4;
    if (from != kMixerOut || !codec || began + frames * kSecond / kRate <= fed_from_ || began >= fed_until_)
        return out;
    // Frames before the codec's sound came to the mixer, or after it, are silence.
    const auto frame_after = [&](Picoseconds time) {
        return time <= began ? 0 : std::min(frames, ((time - began) * kRate + kSecond - 1) / kSecond);
    };
    const std::uint64_t first = frame_after(fed_from_), last = frame_after(fed_until_);
    if (last <= first)
        return out;
    const Bytes sent = codec(began + first * kSecond / kRate, static_cast<std::size_t>(last - first));
    std::copy(sent.begin(), sent.end(), out.begin() + static_cast<std::ptrdiff_t>(4 * first));
    return out;
}

}  // namespace vitaemu
