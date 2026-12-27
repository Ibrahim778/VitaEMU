// The Allegrex's two caches with what is in them: 16 KiB each, two ways, lines of 64 bytes, written back only when a
// line has to go or `cache` says so. Neither sees the other nor what anybody else does to memory
// (docs/hardware/psp.md, "The caches").
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>

#include "core/bus.h"

namespace vitaemu {

class AllegrexCaches {
public:
    static constexpr std::uint32_t kLine = 64, kSets = 128;
    using Bytes = std::array<std::uint8_t, kLine>;
    // Memory's side: a whole line from it and to it, by physical address. False: nothing is there.
    struct Memory {
        std::function<bool(Addr, Bytes&)> read;
        std::function<bool(Addr, const Bytes&)> write;
    };
    explicit AllegrexCaches(Memory memory) : memory_(std::move(memory)) {}

    void reset() {
        code_ = {};
        data_ = {};
    }

    // Bit 30 of an address goes around the caches, and the hardware's registers are never in one.
    static bool holds(std::uint32_t vaddr) {
        const Addr phys = vaddr & 0x1FFF'FFFF;
        return !(vaddr & 0x6000'0000) && (phys < 0x1C00'0000 || phys >= 0x1FC0'0000);
    }

    // What became of a line. `came`: it was not there; `went`: a changed one was written back.
    struct Fate {
        bool came = false, went = false;
        bool failed = false;  // memory did not answer
    };
    // The line of an address, brought here if need be. Good until the next call; nullptr if memory did not answer.
    const Bytes* code(std::uint32_t vaddr, Fate& fate);
    Bytes* data(std::uint32_t vaddr, bool write, Fate& fate);

    // `cache`. False: nobody has said what this command does.
    bool obey(unsigned command, std::uint32_t vaddr, std::uint32_t& taglo, std::uint32_t& taghi, Fate& fate);

private:
    // Bits 0 to 18 are the address from bit 13 on, as the program gave it; two are compared without the segment.
    static constexpr std::uint32_t kThere = 1u << 19, kChanged = 1u << 20, kTag = 0x7'FFFF, kCompared = 0xFFFF;
    struct Way {
        std::uint32_t tag = 0;
        bool locked = false;
        Bytes bytes = {};
    };
    struct Set {
        std::array<Way, 2> ways;
        unsigned older = 0;  // the way that goes next
    };
    using Cache = std::array<Set, kSets>;

    static Set& set_of(Cache& cache, std::uint32_t vaddr) { return cache[vaddr / kLine % kSets]; }
    static Way* find(Cache& cache, std::uint32_t vaddr);
    static Addr address(const Way& way, std::uint32_t vaddr);
    static void drop(Set& set, Way& way);
    bool write_back(Way& way, std::uint32_t vaddr, Fate& fate);
    Way* bring(Cache& cache, std::uint32_t vaddr, bool read, Fate& fate);

    Memory memory_;
    Cache code_, data_;
};

}  // namespace vitaemu
