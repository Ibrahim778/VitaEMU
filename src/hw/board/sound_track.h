// What the machine plays, put together as one track: 48,000 frames a second of two channels
// of 16 bits. docs/hardware/audio.md.
#pragma once

#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <vector>

#include "common/bytes.h"
#include "core/scheduler.h"
#include "hw/soc/sound_line.h"

namespace vitaemu {

class SoundTrack {
public:
    // Frames that begin at this time, left and right in turn. What plays at once is added up.
    void add(Picoseconds at, ByteSpan samples);
    // The track from where the last call left off up to this time, silence included. What
    // is added later for an earlier time is heard from here on.
    std::vector<std::int16_t> take(Picoseconds until);

private:
    std::deque<std::int32_t> samples_;  // from frame `taken_`
    std::uint64_t taken_ = 0;
};

// A WAV file of such a track, complete once this is gone.
class SoundFile {
public:
    explicit SoundFile(const std::filesystem::path& path);  // std::runtime_error if it cannot be written
    ~SoundFile();
    SoundFile(const SoundFile&) = delete;
    SoundFile& operator=(const SoundFile&) = delete;
    SoundFile(SoundFile&&) = delete;
    SoundFile& operator=(SoundFile&&) = delete;
    void add(const std::vector<std::int16_t>& samples);

private:
    void header();
    std::ofstream file_;
    std::uint64_t bytes_ = 0;
};

}  // namespace vitaemu
