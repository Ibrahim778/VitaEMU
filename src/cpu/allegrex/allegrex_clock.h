// How long the Allegrex takes for what it runs: results that come late, units that are busy, its caches and the
// memory behind them (docs/hardware/psp.md, "Time"). The caches here know which lines they have and hold no data,
// so nothing but time depends on them.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/bus.h"

namespace vitaemu {

// Registers as sets of bits: 0 to 31 the general ones, 32 to 63 the FPU's, then a few that have no number of
// their own, and from 128 the vector unit's.
struct AllegrexSet {
    enum Other : unsigned { product = 64, fpu_condition, vector_condition, vector_control };
    std::array<std::uint64_t, 4> bits = {};
    void add(unsigned reg) { bits[reg / 64] |= 1ull << reg % 64; }
    bool touches(const AllegrexSet& o) const {
        return (bits[0] & o.bits[0]) | (bits[1] & o.bits[1]) | (bits[2] & o.bits[2]) | (bits[3] & o.bits[3]);
    }
    void drop(const AllegrexSet& o) {
        for (unsigned i = 0; i < 4; i++)
            bits[i] &= ~o.bits[i];
    }
    bool any() const { return bits[0] | bits[1] | bits[2] | bits[3]; }
};

// What an instruction needs, and when what it gives is there, in clocks from the one in which it begins.
struct AllegrexUses {
    enum class Unit : std::uint8_t { None, Fpu, Vector, Load, Store };
    AllegrexSet needs;  // what it works with
    AllegrexSet moves;  // what it only takes elsewhere: that may come `sooner`
    AllegrexSet gives;
    std::uint8_t late = 1;        // when others can work with it
    std::uint8_t sooner = 0;      // and how much earlier they can take it elsewhere
    std::uint8_t hold = 1;        // until the next instruction begins
    Unit unit = Unit::None;
    std::uint8_t busy = 1;        // until its unit takes another; for a store, until another store
    std::uint8_t before_load = 0;  // for a store: until a load
    bool divides = false;         // `late` depends on the number in rs
    bool with_sign = false;
    bool computes = false;        // in the vector unit
    bool jumps = false;           // always
    bool halts = false;
    std::uint8_t command = 0xFF;  // of `cache`
};
AllegrexUses allegrex_uses(std::uint32_t op);

class AllegrexClock {
public:
    // Memory, by physical address, and what it costs in clocks.
    struct Memory {
        Addr base = 0, size = 0;
        unsigned miss = 0;   // a line that comes into a cache
        unsigned load = 0;   // one that goes around the cache
        unsigned store = 0;  // the same, when many follow each other
        unsigned code = 0;   // an instruction that is fetched around the cache
        bool rows = false;   // another row than the last one costs more
    };
    explicit AllegrexClock(std::span<const Memory> memory) : memory_(memory.begin(), memory.end()) {}

    // From inside an instruction: it reaches memory; it is `cache` for this address.
    void reaches(std::uint32_t vaddr, bool write);
    void commands(std::uint32_t vaddr) { commanded_ = vaddr; }

    enum class Went : std::uint8_t { On, Away, OverTheSlot };  // a likely branch that is not taken leaves its slot out
    // The clocks of the instruction that has just run. `gpr`: the registers, for a division.
    unsigned ran(std::uint32_t pc, std::uint32_t op, const std::uint32_t (&gpr)[32], Went went);

private:
    static constexpr std::uint32_t kLine = 64, kSets = 128, kNone = 0xFFFF'FFFF;
    // 16 KiB of two ways. The way that was used last is the first.
    class Lines {
    public:
        // False: it was not there, and now it is. `lost`: another that has to be written back had to go for it.
        bool use(std::uint32_t line, bool write, bool& lost);
        bool has(std::uint32_t line) const;
        bool drop(std::uint32_t line);           // whether it had to be written back
        bool clean(std::uint32_t line);
        bool drop_oldest_of(std::uint32_t set);  // the same

    private:
        struct Way {
            std::uint32_t line = kNone;
            bool changed = false;
        };
        std::array<std::array<Way, 2>, kSets> sets_;
    };
    struct Result {
        AllegrexSet what;
        std::uint64_t ready = 0, number = 0;
        std::uint8_t sooner = 0;
        bool computed = false;
    };
    struct Reached {
        std::uint32_t vaddr = 0;
        bool write = false;
    };

    static bool cached(std::uint32_t vaddr) { return !(vaddr & 0x6000'0000); }
    const Memory& at(Addr phys) const;
    unsigned row(const Memory& memory, Addr phys);
    std::uint64_t bring(Lines& lines, std::uint32_t vaddr, bool write);  // the clocks for a line, 0 if it is there
    std::uint64_t reach(std::uint64_t now, const Reached& what);
    unsigned obey(unsigned command, std::uint32_t vaddr);
    const AllegrexUses& uses(std::uint32_t op);

    std::vector<Memory> memory_;
    Lines code_, data_;
    std::uint32_t fetched_ = kNone;  // the last line of code
    std::uint32_t filled_ = kNone;   // the last line of data that came, and when it is wholly there
    std::uint64_t filled_at_ = 0;
    Addr row_ = kNone;
    std::uint64_t now_ = 0, number_ = 0;
    std::vector<Result> under_way_;
    std::uint64_t fpu_free_ = 0, vector_free_ = 0, store_free_ = 0, load_free_ = 0;
    std::uint64_t written_at_ = 0;  // when everything that goes around the cache is in memory
    std::array<Reached, 8> reached_;
    unsigned reaches_ = 0;
    std::uint32_t commanded_ = 0;
    struct Known {
        std::uint32_t op = 0;
        bool filled = false;
        AllegrexUses uses;
    };
    std::vector<Known> known_ = std::vector<Known>(4096);  // by a hash of the instruction
};

}  // namespace vitaemu
