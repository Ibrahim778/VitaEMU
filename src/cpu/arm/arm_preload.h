// The preload engine of a Cortex-A9: it asks the level 2 cache for blocks of memory, a line after the other,
// while the core does something else. By the Cortex-A9 Technical Reference Manual (chapter 9);
// docs/hardware/cortex-a9.md, "The preload engine". Like the caches it is only about time: nothing is read here.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <vector>

#include "core/bus.h"

namespace vitaemu {

class ArmPreload {
public:
    static constexpr unsigned kPlaces = 16;      // for channels that wait
    static constexpr std::uint32_t kNone = ~0u;  // a line that has no address
    // What the core's event counters can count of it.
    struct Counts {
        std::uint64_t asked = 0, skipped = 0, flushed = 0, done = 0, refused = 0, programmed = 0;
    };
    // Physical addresses by pages of 4 KiB; none: no translation.
    using Page = std::function<std::optional<Addr>(std::uint32_t address)>;

    // The lines (physical address / 32) of a channel in their order. `shape` is the second register of the operation:
    // the length of a block less 1 from bit 18, the stride from bit 10, the number of blocks less 1 from bit 2, in
    // words.
    static std::vector<std::uint32_t> lines(std::uint32_t address, std::uint32_t shape, const Page& page);

    // Times are in any unit, as long as it is the same everywhere.
    void program(std::vector<std::uint32_t> lines, std::uint32_t space, std::uint64_t now);
    void flush(std::uint64_t now);
    void pause(std::uint64_t now);
    void resume(std::uint64_t now);
    void kill(std::uint64_t now);
    // The translations of an address space (ASID) are no longer good; none: of all.
    void forget(std::optional<std::uint32_t> space, std::uint64_t now);
    // From one line to the next.
    void set_pace(std::uint64_t each, std::uint64_t now);

    void settle(std::uint64_t now);  // asks for all that is due by then
    bool works() const { return !paused_ && (active_ || !waiting_.empty()); }
    bool has() const { return active_ || !waiting_.empty(); }
    bool running() const { return active_.has_value(); }
    unsigned places() const { return kPlaces - static_cast<unsigned>(waiting_.size()); }
    const Counts& counts() const { return counts_; }
    void reset();

    std::function<void(std::uint32_t line, std::uint64_t at)> ask;  // the level 2 cache

private:
    struct Channel {
        std::vector<std::uint32_t> lines;
        std::uint32_t space = 0;
        std::size_t next = 0;
    };
    std::deque<Channel> waiting_;
    std::optional<Channel> active_;
    bool paused_ = false;
    std::uint64_t each_ = 1, due_ = 0;  // when the next line is asked for
    Counts counts_;
};

}  // namespace vitaemu
