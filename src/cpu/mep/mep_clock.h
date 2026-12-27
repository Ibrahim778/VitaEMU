// How long a MeP core takes for what it runs: the waits in its pipeline, and for memory (docs/hardware/venezia.md,
// "Time"). The cache here knows which lines it has and holds no data, so nothing but time depends on it.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace vitaemu {

// The lines a cache has. The one that was used least recently goes first.
class MepCacheLines {
public:
    static constexpr std::uint32_t kLine = 64;
    MepCacheLines(std::uint32_t size, unsigned ways) : ways_(ways), sets_(size / kLine / ways), lines_(size / kLine, kNone) {}

    // The line at `addr` is used. False: it was not there, and now it is.
    bool use(std::uint32_t addr) {
        std::uint32_t* const set = &lines_[addr / kLine % sets_ * ways_];
        const std::uint32_t line = addr / kLine;
        if (set[0] == line)
            return true;
        unsigned way = 1;
        while (way < ways_ && set[way] != line)
            way++;
        const bool there = way < ways_;
        for (way = there ? way : ways_ - 1; way; way--)
            set[way] = set[way - 1];
        set[0] = line;
        return there;
    }
    void drop(std::uint32_t addr);

private:
    static constexpr std::uint32_t kNone = 0xFFFF'FFFF;  // no line: they are numbered to 03FFFFFF
    unsigned ways_;
    std::uint32_t sets_;
    std::vector<std::uint32_t> lines_;  // of a set beside each other, the last used first
};

class MepClock {
public:
    struct Kind {
        std::uint32_t cache = 0;                    // the data cache's bytes, if it has one
        unsigned ways = 1;
        unsigned miss = 0;                          // the clocks a line takes to come
        int (*reach)(std::uint32_t addr) = nullptr;  // those an address takes that the cache is not for, or one of these
    };
    static constexpr int kCached = -1, kFar = -2;
    unsigned far_clocks = 0;  // those that kFar takes, for a core whose own clock changes
    explicit MepClock(const Kind& kind) : kind_(kind), lines_(kind.cache, kind.ways) {}

    // From inside an instruction: it reaches memory, and it is `cache` or `pref`.
    void reaches(std::uint32_t addr) {
        if (const int clocks = kind_.reach(addr); clocks != kCached)
            waited_ += clocks == kFar ? far_clocks : static_cast<unsigned>(clocks);
        else if (!lines_.use(addr))
            waited_ += kind_.miss;
    }
    void command(unsigned what, std::uint32_t addr);
    void prefetch(std::uint32_t addr);

    // The clocks of the instruction that has just run. `length`: 2, 4, or 8 for a bundle, of which `op` and
    // `ext` are the core's part.
    unsigned ran(unsigned length, std::uint32_t op, std::uint32_t ext, bool jumped);

    // Time that went over the end of a turn, and is taken from the next.
    std::uint64_t owed = 0;

private:
    Kind kind_;
    MepCacheLines lines_;
    unsigned waited_ = 0;                     // by this instruction, for memory
    std::array<std::uint32_t, 2> late_ = {};  // results that the next instruction finds one clock late, and two
};

// What an instruction reads, and which of its results come late: a bit for each general register, and kProduct for
// $hi and $lo. `busy`: clocks for which it holds up everything.
struct MepUses {
    static constexpr std::uint32_t kProduct = 1u << 16;
    std::uint32_t reads = 0, late = 0;
    std::uint8_t delay = 0, busy = 0;
};
MepUses mep_uses(std::uint32_t op, std::uint32_t ext);

}  // namespace vitaemu
