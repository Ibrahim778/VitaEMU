#include "hw/board/sound_track.h"

#include <algorithm>
#include <stdexcept>

namespace vitaemu {

namespace {
// Rounded: a piece that goes on where another ended begins at the next frame.
std::uint64_t frame_at(Picoseconds time) {
    constexpr Picoseconds kSecond = 1'000'000'000'000;
    return time / kSecond * kSoundRate + (time % kSecond * kSoundRate + kSecond / 2) / kSecond;
}
}  // namespace

void SoundTrack::add(Picoseconds at, ByteSpan samples) {
    std::size_t place = static_cast<std::size_t>(std::max(frame_at(at), taken_) - taken_) * 2;
    const std::size_t count = samples.size() / 4 * 2;
    if (samples_.size() < place + count)
        samples_.resize(place + count);
    for (std::size_t i = 0; i < count; i++)
        samples_[place++] += static_cast<std::int16_t>(samples[2 * i] | samples[2 * i + 1] << 8);
}

std::vector<std::int16_t> SoundTrack::take(Picoseconds until) {
    const std::uint64_t end = std::max(frame_at(until), taken_);
    std::vector<std::int16_t> out(static_cast<std::size_t>(end - taken_) * 2);
    const std::size_t have = std::min(out.size(), samples_.size());
    for (std::size_t i = 0; i < have; i++)
        out[i] = static_cast<std::int16_t>(std::clamp(samples_[i], -32768, 32767));
    samples_.erase(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(have));
    taken_ = end;
    return out;
}

SoundFile::SoundFile(const std::filesystem::path& path) : file_(path, std::ios::binary | std::ios::trunc) {
    header();
    if (!file_)
        throw std::runtime_error("cannot write " + path.string());
}

SoundFile::~SoundFile() {
    file_.seekp(0);
    header();
}

void SoundFile::add(const std::vector<std::int16_t>& samples) {
    Bytes bytes;
    bytes.reserve(samples.size() * 2);
    for (const std::int16_t s : samples) {
        bytes.push_back(static_cast<std::uint8_t>(s));
        bytes.push_back(static_cast<std::uint8_t>(s >> 8));
    }
    file_.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes_ += bytes.size();
}

void SoundFile::header() {
    // The sizes have 32 bits: past six hours a player sees only the first part.
    const std::uint32_t size = static_cast<std::uint32_t>(std::min<std::uint64_t>(bytes_, 0xFFFF'FFFF - 36));
    const auto text = [&](const char* four) { file_.write(four, 4); };
    const auto number = [&](std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; i++)
            file_.put(static_cast<char>(value >> (8 * i)));
    };
    text("RIFF"), number(size + 36, 4), text("WAVE");
    text("fmt "), number(16, 4), number(1, 2), number(2, 2);
    number(kSoundRate, 4), number(kSoundRate * 4, 4), number(4, 2), number(16, 2);
    text("data"), number(size, 4);
}

}  // namespace vitaemu
