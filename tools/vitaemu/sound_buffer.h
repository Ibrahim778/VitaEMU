// What is between a machine that hands over its sound picture by picture and a speaker that asks for it on a thread of
// its own. One thread puts, one takes, and neither waits for the other. No speaker is needed for it.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "hw/board/sound_track.h"

class SoundBuffer {
public:
    // Frames of two samples. So many are to be there before a sound begins: the machine's pictures do not come evenly.
    static constexpr std::size_t kLeast = vitaemu::kSoundRate * 8 / 100;
    static constexpr std::size_t kMost = vitaemu::kSoundRate / 2;  // and after sounds that broke off, up to so many

    // Left and right in turn, silence included. What there is no room for is left out.
    void put(const std::vector<std::int16_t>& samples) {
        const std::size_t end = put_.load(std::memory_order_relaxed);
        const std::size_t room = kRoom - (end - taken_.load(std::memory_order_acquire));
        const std::size_t frames = std::min(samples.size() / 2, room);
        for (std::size_t i = 0; i < frames; i++)
            frames_[(end + i) % kRoom] = {samples[2 * i], samples[2 * i + 1]};
        put_.store(end + frames, std::memory_order_release);
    }

    // Fills all `count` frames at `out`, with silence where there is no sound.
    void take(std::int16_t* out, std::size_t count) {
        std::size_t at = taken_.load(std::memory_order_relaxed);
        std::size_t there = put_.load(std::memory_order_acquire) - at;
        if (!plays_ && there >= ahead_)
            plays_ = true;
        std::size_t given = 0;
        if (plays_) {
            // More than is needed only makes the sound late. Silence can go without being missed.
            for (; there > std::max(ahead_, count) + kSpare && (frames_[at % kRoom].silent() || there > kFar); there--)
                at++;
            for (; given < count && there; given++, there--) {
                const Frame& frame = frames_[at++ % kRoom];
                out[2 * given] = frame.left;
                out[2 * given + 1] = frame.right;
                heard_ = !frame.silent();
            }
            if (given < count) {
                plays_ = false;
                if (heard_)  // it broke off in the middle of a sound: more of the next one is waited for
                    ahead_ = std::min(ahead_ * 2, kMost);
                heard_ = false;
                steady_ = 0;
            } else if ((steady_ += count) >= kCalm) {
                ahead_ = std::max(ahead_ / 2, kLeast);
                steady_ = 0;
            }
        }
        std::fill(out + 2 * given, out + 2 * count, std::int16_t{0});
        taken_.store(at, std::memory_order_release);
    }

private:
    struct Frame {
        std::int16_t left = 0;
        std::int16_t right = 0;
        bool silent() const { return !left && !right; }
    };
    static constexpr std::size_t kSpare = vitaemu::kSoundRate / 25;
    static constexpr std::size_t kFar = vitaemu::kSoundRate;         // later than this, sound is left out as well
    static constexpr std::size_t kCalm = vitaemu::kSoundRate * 20;  // after so many without a break, less is enough
    static constexpr std::size_t kRoom = std::size_t{1} << 17;
    std::vector<Frame> frames_ = std::vector<Frame>(kRoom);
    std::atomic<std::size_t> put_ = 0;  // frames since the beginning, as taken_
    std::atomic<std::size_t> taken_ = 0;
    // Of the thread that takes:
    std::size_t ahead_ = kLeast;
    std::size_t steady_ = 0;
    bool plays_ = false;
    bool heard_ = false;  // the last frame was no silence
};
