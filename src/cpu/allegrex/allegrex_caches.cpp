#include "cpu/allegrex/allegrex_caches.h"

namespace vitaemu {

AllegrexCaches::Way* AllegrexCaches::find(Cache& cache, std::uint32_t vaddr) {
    for (Way& way : set_of(cache, vaddr).ways) {
        if ((way.tag & kThere) && !((way.tag ^ vaddr >> 13) & kCompared))
            return &way;
    }
    return nullptr;
}

// Where in memory a way's line belongs; `vaddr` says which set it is in.
Addr AllegrexCaches::address(const Way& way, std::uint32_t vaddr) {
    return (way.tag & kCompared) << 13 | (vaddr & (kSets - 1) * kLine);
}

void AllegrexCaches::drop(Set& set, Way& way) {
    way.tag &= ~(kThere | kChanged);
    way.locked = false;
    set.older = static_cast<unsigned>(&way - set.ways.data());
}

bool AllegrexCaches::write_back(Way& way, std::uint32_t vaddr, Fate& fate) {
    if ((way.tag & (kThere | kChanged)) != (kThere | kChanged))
        return true;
    way.tag &= ~kChanged;
    fate.went = true;
    fate.failed = !memory_.write(address(way, vaddr), way.bytes);
    return !fate.failed;
}

// Without `read` the line is only claimed, with the bytes that lie there.
AllegrexCaches::Way* AllegrexCaches::bring(Cache& cache, std::uint32_t vaddr, bool read, Fate& fate) {
    Set& set = set_of(cache, vaddr);
    Way* way = find(cache, vaddr);
    if (!way) {
        fate.came = true;
        way = &set.ways[set.older];
        if (way->locked && !set.ways[set.older ^ 1].locked)
            way = &set.ways[set.older ^ 1];
        if (!write_back(*way, vaddr, fate))
            return nullptr;
        way->tag = 0;
        way->locked = false;
        if (read && !memory_.read(vaddr & 0x1FFF'FFFF & ~(kLine - 1), way->bytes)) {
            fate.failed = true;
            return nullptr;
        }
        way->tag = (vaddr >> 13 & kTag) | kThere;
    }
    set.older = way == set.ways.data() ? 1 : 0;
    return way;
}

const AllegrexCaches::Bytes* AllegrexCaches::code(std::uint32_t vaddr, Fate& fate) {
    const Way* way = bring(code_, vaddr, true, fate);
    return way ? &way->bytes : nullptr;
}

AllegrexCaches::Bytes* AllegrexCaches::data(std::uint32_t vaddr, bool write, Fate& fate) {
    Way* way = bring(data_, vaddr, true, fate);
    if (way && write)
        way->tag |= kChanged;
    return way ? &way->bytes : nullptr;
}

bool AllegrexCaches::obey(unsigned command, std::uint32_t vaddr, std::uint32_t& taglo, std::uint32_t& taghi,
                          Fate& fate) {
    Cache& cache = command & 0x10 ? data_ : code_;
    Set& set = set_of(cache, vaddr);
    switch (command) {
    case 0x00:
    case 0x10:
        taglo = set.ways[0].tag;
        taghi = set.ways[1].tag;
        return true;
    case 0x01:
    case 0x11:
        set.ways[0].tag = taglo & (kTag | kThere | kChanged);
        set.ways[1].tag = taghi & (kTag | kThere | kChanged);
        return true;
    case 0x02:
    case 0x12:  // the kernel reads TagLo after it and throws that away
        return true;
    case 0x03:
    case 0x13:  // the kernel's other half of "drop everything"
    case 0x06:
    case 0x16: set.ways[0].locked = set.ways[1].locked = false; return true;
    case 0x04:
    case 0x14: {
        Way& oldest = set.ways[set.older];
        Way& way = oldest.tag & kThere ? oldest : set.ways[set.older ^ 1];
        write_back(way, vaddr, fate);
        drop(set, way);
        return true;
    }
    case 0x08:
    case 0x19:
    case 0x1B:
        if (Way* way = find(cache, vaddr)) {
            if (command == 0x1B)
                write_back(*way, vaddr, fate);
            drop(set, *way);
        }
        return true;
    case 0x1A:
        if (Way* way = find(cache, vaddr))
            write_back(*way, vaddr, fate);
        return true;
    case 0x0A:
    case 0x0B:
    case 0x1E:
    case 0x1F:
    case 0x18:
    case 0x1C: {
        if (!holds(vaddr))
            return true;
        const bool claims = command == 0x18 || command == 0x1C;
        if (Way* way = bring(cache, vaddr, !claims, fate)) {
            if (claims)
                way->tag |= kChanged;
            if (command == 0x0B || command == 0x1C || command == 0x1F)
                way->locked = true;
        }
        return true;
    }
    default: return false;
    }
}

}  // namespace vitaemu
