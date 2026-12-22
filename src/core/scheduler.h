// The machine's one clock, in picoseconds, and its timed events. No host time enters.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <utility>

namespace vitaemu {

using Picoseconds = std::uint64_t;

class Scheduler {
public:
    Picoseconds now() const { return now_; }
    // Moves the clock forward, firing every event that falls due, in time order and,
    // for equal times, in the order they were scheduled. An event may schedule others.
    void advance(Picoseconds dt);
    std::uint64_t schedule(Picoseconds delay, std::function<void()> fn);  // returns an id for cancel
    void cancel(std::uint64_t id);
    Picoseconds until_next_event() const;  // UINT64_MAX if there is none

private:
    Picoseconds now_ = 0;
    std::uint64_t next_id_ = 1;
    std::map<std::pair<Picoseconds, std::uint64_t>, std::function<void()>> events_;
};

}  // namespace vitaemu
