#include "hw/soc/bus_errors.h"

#include <iterator>
#include <stdexcept>

namespace vitaemu {

namespace {
constexpr Addr kPervasive2 = 0xE3110000;
// Which device's words have an error (a bit each, in two words), and which bus has one; the secure side's are 0x40 on.
constexpr Addr kDevices[] = {kPervasive2 + 0xD80, kPervasive2 + 0xD90}, kBuses = kPervasive2 + 0xD94, kSecure = 0x40;

// The devices that keep an error themselves: where the address and the words about it are, without and with the secure
// side.
struct Target {
    Addr base, size;
    unsigned word;
    std::uint32_t bit;
    Addr address[2], attribute[2];
};
constexpr Target dmac_words(Addr base, unsigned n) {
    return {base, 0x1000, 0, 1u << n, {base + 0x110, base + 0x118}, {base + 0x114, base + 0x11C}};
}
constexpr Target kTargets[] = {
    dmac_words(0xE3000000, 0),
    dmac_words(0xE3010000, 1),
    dmac_words(0xE5000000, 2),
    dmac_words(0xE5010000, 3),
    {0xE0400000, 0x1000, 0, 0x10, {0xE0400810, 0xE0400818}, {0xE0400814, 0xE040081C}},
    dmac_words(0xE0410000, 5),
    dmac_words(0xE50C0000, 6),
    {0xE6000000, 0x10000, 0, 0x4000, {0xE600C008, 0xE60083A8}, {0xE600C000, 0xE60083A0}},
    {0xE5880000, 0x10000, 0, 0x8000, {0xE588C008, 0xE58883A8}, {0xE588C000, 0xE58883A0}},
    {0xE3100000, 0x10000, 0, 0x100000, {0xE310013C, 0xE3100134}, {0xE3100138, 0xE3100130}},
    {kPervasive2,
     0x1000,
     0,
     0x200000,
     {kPervasive2 + 0xD34, kPervasive2 + 0xD74},
     {kPervasive2 + 0xD38, kPervasive2 + 0xD78}},
    {0xE50D0000, 0x2000, 0, 0x400000, {0xE50D10F0, 0xE50D10F8}, {0xE50D10F4, 0xE50D10FC}},
    {0xE20B0000, 0x10000, 1, 0x8, {0xE20BF000, 0xE20BF008}, {0xE20BF004, 0xE20BF00C}},
    {0xE5800000, 0x10000, 1, 0x8000, {0xE580FFF0, 0xE580FFE8}, {0xE580FFF4, 0xE580FFEC}},
    {0xE5810000, 0x10000, 1, 0x4000, {0xE581FFF0, 0xE581FFE8}, {0xE581FFF4, 0xE581FFEC}},
};

// The buses, with the bit that each has in kBuses. An agent on one is so many bytes from the bus's own registers.
constexpr struct {
    Addr base;
    unsigned count, bit;
} kBusRows[] = {{0xEC000000, 7, 0}, {0xED000000, 10, 8}, {0xEE000000, 7, 24}};
constexpr Addr kBusSize = 0x100000, kFlags = 0x110, kInitiators = 0x40000, kAgentsEnd = 0x60000, kAgentSize = 0x400;
constexpr Addr kStatus = 0x28, kLog = 0x58, kLogMaster = 0x5C, kLogAddress = 0x60;

// What public drivers of this kind of interconnect say of an agent's words.
constexpr std::uint32_t kInitiatorError = 1u << 28, kAnother = 1u << 31, kHole = 2u << 24;
constexpr std::uint32_t kWrite = 1, kRead = 2;

int bus_of(Addr addr) {
    for (const auto& row : kBusRows) {
        if (addr >= row.base && addr - row.base < row.count * kBusSize)
            return static_cast<int>(row.bit + (addr - row.base) / kBusSize);
    }
    return -1;
}
}  // namespace

BusErrors::Master BusErrors::dmac(unsigned n) {
    static constexpr Master kDmac[] = {{16, 0xEC640000}, {17, 0xEC640400}, {18, 0xEC240000}, {19, 0xEC240400},
                                       {20, 0xED440000}, {21, 0xED440400}, {46, 0xEC540000}};
    if (n >= std::size(kDmac))
        throw std::out_of_range("BusErrors::dmac");
    return kDmac[n];
}

bool BusErrors::known(Addr addr) {
    if (addr % 4)
        return false;
    if (bus_of(addr) >= 0) {
        const Addr offset = addr % kBusSize;
        if (offset < kInitiators)
            return offset >= kFlags && offset < kFlags + 5 * 0x20 && (offset - kFlags) % 0x20 < 8;
        if (offset >= kAgentsEnd)
            return false;
        const Addr word = offset % kAgentSize & ~Addr{4};
        return word == 0 || word == 0x18 || word == 0x20 || word == kStatus || word == kLog || word == kLogAddress;
    }
    for (const Addr side : {Addr{0}, kSecure}) {
        if (addr == kDevices[0] + side || addr == kDevices[1] + side || addr == kBuses + side)
            return true;
    }
    for (const Target& t : kTargets) {
        for (unsigned side = 0; side < 2; side++) {
            if (addr == t.address[side] || addr == t.attribute[side])
                return true;
        }
    }
    const Addr page = addr & ~Addr{0xFFF};
    const Addr offset = addr & 0xFFF;
    if (page ==
        kPervasive2) {  // of memories inside the chip, and what Venezia was refused; the VIP's are with its other words
        return (offset >= 0xD00 && offset < 0xD80 && (offset % 0x10 == 4 || offset % 0x10 == 8)) ||
               (offset >= 0x348 && offset < 0x354);
    }
    // Of the bridge to the PSP's registers, the side that Kermit does not have
    return page == 0xE8001000 && (offset == 0x108 || (offset >= 0x110 && offset < 0x120));
}

void BusErrors::note(const Master& master, Addr addr, bool write, bool secure) {
    noted_++;
    for (const Target& t : kTargets) {
        if (addr >= t.base && addr - t.base < t.size) {
            std::uint32_t& devices = words_[kDevices[t.word] + (secure ? kSecure : 0)];
            if (!(devices & t.bit)) {
                devices |= t.bit;
                words_[t.address[secure]] = addr;
                words_[t.attribute[secure]] =
                    std::uint32_t{master.id} << 16 | (write ? kWrite : kRead) << 8 | 1;  // 1: nothing is there
            }
            line(secure);
            return;
        }
    }
    std::uint32_t& log = words_[master.agent + kLog];
    if (log) {
        log |= kAnother;
    } else {
        log = kHole | (write ? kWrite : kRead);
        words_[master.agent + kLogMaster] = master.id;
        words_[master.agent + kLogAddress] = addr;
    }
    words_[master.agent + kStatus] |= kInitiatorError;
    // Of a bus's initiators each has three flags: two for an answer that took too long, and one for an error.
    words_[(master.agent & ~(kBusSize - 1)) + kFlags] |= 4u
                                                         << 3 * ((master.agent % kBusSize - kInitiators) / kAgentSize);
    words_[kBuses + (secure ? kSecure : 0)] |= 1u << bus_of(master.agent);
    line(secure);
}

bool BusErrors::read(Addr addr, unsigned size, std::uint32_t& value) const {
    if (size != 4 || !known(addr))
        return false;
    const auto found = words_.find(addr);
    value = found == words_.end() ? 0 : found->second;
    return true;
}

bool BusErrors::write(Addr addr, unsigned size, std::uint32_t value) {
    const Addr word = addr % kBusSize % kAgentSize;
    if (size != 4 || !known(addr) || bus_of(addr) < 0 || addr % kBusSize < kInitiators ||
        (word != kStatus && word != kLog))
        return false;
    const auto found = words_.find(addr);
    if (found == words_.end() || !found->second)
        return true;
    // A bit that is written goes.
    found->second &= ~value;
    if (word == kStatus && !found->second) {
        const Addr bus = addr & ~(kBusSize - 1);
        std::uint32_t& flags = words_[bus + kFlags];
        flags &= ~(4u << 3 * ((addr % kBusSize - kInitiators) / kAgentSize));
        if (!flags) {
            for (const bool secure : {false, true}) {
                words_[kBuses + (secure ? kSecure : 0)] &= ~(1u << bus_of(addr));
                line(secure);
            }
        }
    }
    return true;
}

void BusErrors::line(bool secure) {
    const Addr side = secure ? kSecure : 0;
    const bool level = words_[kDevices[0] + side] || words_[kDevices[1] + side] || words_[kBuses + side];
    if (level != level_[secure]) {
        level_[secure] = level;
        if (on_interrupt)
            on_interrupt(secure, level);
    }
}

}  // namespace vitaemu
