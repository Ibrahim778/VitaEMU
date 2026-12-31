// What is between a machine that hands over its sound picture by picture and a speaker that asks for it on a thread of
// its own. One thread puts, one takes, and neither waits for the other. No speaker is needed for it.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "hw/board/sound_track.h"

class SoundBuffer {
public:
    // Frames of two samples. So many are to be left whenever the speaker has taken its part: the machine's pictures do
    // not come evenly. After sounds that broke off it is more.
    static constexpr std::size_t kLeast = vitaemu::kSoundRate * 3 / 100;
    static constexpr std::size_t kMost = vitaemu::kSoundRate / 10;
    // And so many more before it begins, as nobody knows yet how evenly they come: a picture's, and a little.
    static constexpr std::size_t kFirst = vitaemu::kSoundRate / 50;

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
        at_ = taken_.load(std::memory_order_relaxed);
        there_ = put_.load(std::memory_order_acquire) - at_;
        if (!plays_ && there_ >= count + left_ + kFirst) {
            plays_ = true;
            look_again();
        }
        std::size_t given = 0;
        if (plays_) {
            if (there_ > count + kFar) {  // the speaker stood still, or the machine ran ahead: too much to work off
                pass(there_ - count - left_ - kFirst);
                part_ = 0;
                look_again();
            }
            watch(count);
            for (; given < count && there_ >= (part_ ? 3 : 1); given++) {
                if (!part_)
                    shorten_silence();
                const Frame frame = part_ ? between() : frames_[at_ % kRoom];
                out[2 * given] = frame.left;
                out[2 * given + 1] = frame.right;
                quiet_ = frame.silent() ? quiet_ + 1 : 0;
                go_on();
            }
            if (given < count) {
                plays_ = false;
                part_ = 0;
                if (!quiet_)  // it broke off in the middle of a sound: more is left from now on
                    left_ = std::min(left_ * 2, kMost);
                calm_ = 0;
            } else if ((calm_ += count) >= kCalm) {
                left_ = std::max(left_ / 2, kLeast);
                calm_ = 0;
            }
        }
        std::fill(out + 2 * given, out + 2 * count, std::int16_t{0});
        taken_.store(at_, std::memory_order_release);
    }

private:
    struct Frame {
        std::int16_t left = 0;
        std::int16_t right = 0;
        bool silent() const { return !left && !right; }
    };

    void pass(std::size_t frames) {
        before_ = frames_[(at_ + frames - 1) % kRoom];
        at_ += frames;
        there_ -= frames;
    }

    void look_again() {
        lowest_ = kRoom;
        watched_ = 0;
        too_many_ = 0;
    }

    // What is always left over only makes the sound late, and with too little it will break off. The clocks of the
    // machine and of the speaker do not go quite alike either, so this never ends.
    void watch(std::size_t count) {
        lowest_ = std::min(lowest_, there_ - std::min(there_, count));
        if ((watched_ += count) < kWatch)
            return;
        const auto lowest = static_cast<std::ptrdiff_t>(lowest_), left = static_cast<std::ptrdiff_t>(left_);
        look_again();
        if (lowest > left + left / 4 || lowest < left / 2)
            too_many_ = lowest - left;
    }

    // Silence can be shorter at once, without being missed.
    void shorten_silence() {
        for (; quiet_ >= kQuiet && too_many_ > 0 && there_ > 1 && frames_[at_ % kRoom].silent(); too_many_--)
            pass(1);
    }

    // To the next frame. In a sound one is left out or added over kParts of them: it is played a little faster or
    // slower for that long, by less than a sixth of a semitone.
    void go_on() {
        if (!part_) {
            if (too_many_ < 0 && quiet_ >= kQuiet) {  // and silence can be longer
                too_many_++;
                return;
            }
            turn_ = there_ < 3 || !too_many_ ? 0 : too_many_ > 0 ? 1 : -1;
        }
        part_ += turn_;
        std::size_t frames = 1;
        if (part_ == kParts) {
            part_ = 0;
            frames = 2;
        } else if (part_ < 0) {
            part_ = kParts - 1;
            frames = 0;
        }
        if (turn_ && !part_ && too_many_)
            too_many_ -= turn_;
        if (frames)
            pass(frames);
    }

    // What sounds `part_` of kParts behind the next frame: a curve through the two on each side (Catmull-Rom).
    Frame between() const {
        const float x = static_cast<float>(part_) / kParts;
        const Frame &b = frames_[at_ % kRoom], &c = frames_[(at_ + 1) % kRoom], &d = frames_[(at_ + 2) % kRoom];
        const auto curve = [x](float p, float q, float r, float s) {
            const float y = q + x / 2 * (r - p + x * (2 * p - 5 * q + 4 * r - s + x * (3 * (q - r) + s - p)));
            return static_cast<std::int16_t>(std::lround(std::clamp(y, -32768.0F, 32767.0F)));
        };
        return {curve(before_.left, b.left, c.left, d.left), curve(before_.right, b.right, c.right, d.right)};
    }

    static constexpr std::size_t kFar = vitaemu::kSoundRate / 4;    // later than this, sound is left out as well
    static constexpr std::size_t kWatch = vitaemu::kSoundRate;      // so long it is watched before it is corrected
    static constexpr std::size_t kCalm = vitaemu::kSoundRate * 10;  // after so many without a break, less is enough
    static constexpr std::size_t kQuiet = vitaemu::kSoundRate / 1000;  // fewer are no silence, but part of a sound
    static constexpr int kParts = 128;
    static constexpr std::size_t kRoom = std::size_t{1} << 17;
    std::vector<Frame> frames_ = std::vector<Frame>(kRoom);
    std::atomic<std::size_t> put_ = 0;  // frames since the beginning, as taken_
    std::atomic<std::size_t> taken_ = 0;
    // Of the thread that takes:
    std::size_t at_ = 0, there_ = 0;  // the next frame, and how many there are from it on
    std::size_t left_ = kLeast;       // so many are to be left
    std::size_t lowest_ = kRoom;      // so many were, at the least, in the last `watched_` frames
    std::size_t watched_ = 0, calm_ = 0;
    std::ptrdiff_t too_many_ = 0;  // frames to leave out; below 0: to add
    int part_ = 0, turn_ = 0;
    Frame before_;           // the one in front of the next
    std::size_t quiet_ = 0;  // frames of silence given last
    bool plays_ = false;
};
