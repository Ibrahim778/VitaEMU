// The unit that hands out geometry memory by the page: lists of free pages, linked through a table in
// memory that the driver has made, and which pages the scenes hold that are being made and drawn.
// docs/hardware/gpu.md (Geometry memory).
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <vector>

#include "hw/gpu/gpu_memory.h"

namespace vitaemu {

class PageLists {
public:
    struct List {
        // The free pages, by their numbers, and the one before the last
        std::uint32_t first = 0, last = 0, before = 0;
        // Taken from this memory: for scenes, and for what is outside of any
        std::uint32_t taken = 0, outside = 0;
    };
    enum Side : unsigned { Geometry, Picture };
    using Place = std::array<std::uint32_t, 2>;  // an address space, and an address there

    void reset();
    // Geometry and pictures have a list each, or both the same
    void split(bool apart);
    const List& list(Side side) const { return lists_[apart_ ? side : Geometry]; }
    void load(Side side, const List& list) { lists_[apart_ ? side : Geometry] = list; }

    // Two scenes are at hand, 0 and 1. What another one holds is kept where the driver has room for it.
    void store(unsigned scene, const Place& where);
    void fetch(unsigned scene, const Place& where);
    void clear(unsigned scene) { held_[scene & 1].clear(); }
    std::size_t held(unsigned scene) const { return held_[scene & 1].size(); }

    // The next free page for a scene; false if there is none, or if most are taken already.
    // table: with a word for each page, the next one of its list and the one before it.
    bool take(unsigned scene, GpuMemory& memory, std::uint32_t table, std::uint32_t most);
    // All that a scene holds goes to the end of a list.
    void give_back(unsigned scene, Side to, GpuMemory& memory, std::uint32_t table);

private:
    std::array<List, 2> lists_{};
    bool apart_ = false;
    std::array<std::vector<std::uint16_t>, 2> held_;
    std::map<Place, std::vector<std::uint16_t>> kept_;
};

}  // namespace vitaemu
