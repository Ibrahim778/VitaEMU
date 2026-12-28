// How many pictures the window gets and how fast the machine runs, for the window's title. No window is needed for it.
#pragma once

#include <chrono>
#include <cmath>
#include <optional>
#include <string>

#include "core/scheduler.h"

class RunRates {
public:
    using Time = std::chrono::nanoseconds;

    void add_picture() { pictures_++; }
    // The machine's clock shows `machine` and the PC's `host`. True if text() is new: about once a second.
    bool tell(vitaemu::Picoseconds machine, Time host) {
        if (!since_) {
            begin(machine, host);
            return false;
        }
        const Time passed = host - since_->host;
        if (passed < kEach)
            return false;
        const double seconds = std::chrono::duration<double>(passed).count();
        const double ran = static_cast<double>(machine - since_->machine) / 1e12;
        text_ = std::to_string(std::lround(pictures_ / seconds)) + " FPS / " +
                std::to_string(std::lround(100 * ran / seconds)) + "% Speed";
        begin(machine, host);
        return true;
    }
    // Of the last second; empty before there was one.
    const std::string& text() const { return text_; }

private:
    // A little less than a second: with a dark screen the clocks are told just once in each.
    static constexpr Time kEach = std::chrono::milliseconds(950);
    struct Clocks {
        vitaemu::Picoseconds machine;
        Time host;
    };
    void begin(vitaemu::Picoseconds machine, Time host) {
        since_ = {machine, host};
        pictures_ = 0;
    }
    std::optional<Clocks> since_;
    unsigned pictures_ = 0;  // since then
    std::string text_;
};
