#include "hw/soc/dmac.h"

#include <algorithm>
#include <cstdio>
#include <utility>
namespace vitaemu {

namespace {
constexpr std::uint32_t kEnd = 0xFFFFFFFF;         // no other tag
constexpr std::uint32_t kInterrupt = 0x1000;       // of a command: say when it is done
// Bits 24-27 ask for coherence with the caches, which are not modelled. Bit 13 is in every
// command that was seen.
constexpr std::uint32_t kIgnored = 0x0F003000;
constexpr std::uint32_t kLength = 0x00FFFFFF;      // above it: addresses that wrap
constexpr std::uint32_t kAsks = 0x00FFC000;        // the devices that ask for each piece: 14-18 from, 19-23 to
constexpr std::uint32_t kWraps = 5;                // the address wraps at 16 bytes: a device's port
constexpr unsigned kLongestChain = 65536;
constexpr Addr kNothing = 0x1D000000;              // reads as zero, takes anything
// Every sound is taken for two channels of 16 bits, 48,000 times a second (docs/STANDINS.md).
constexpr Picoseconds kSoundByte = 1'000'000'000'000 / (48'000 * 4);

bool sound_port(Addr at) { return at == kNothing || (at >= 0xE0420000 && at < 0xE04D1000); }
}  // namespace

Dmac::Dmac(unsigned number, Bus& bus, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now, Random* random)
    : name_("dmac " + std::to_string(number)), bus_(bus), diag_(diag), scheduler_(scheduler), now_(std::move(now)),
      random_(random), channels_(number == 4 ? 16 : 2), common_(number == 4 ? 0x800 : 0x100) {}

Dmac::~Dmac() {
    for (Channel& c : channels_)
        cancel(c);
}

void Dmac::cancel(Channel& channel) {
    if (channel.event)
        scheduler_.cancel(std::exchange(channel.event, 0));
}

void Dmac::reset() {
    for (Channel& c : channels_) {
        cancel(c);
        c = Channel{};
    }
    settings_[0] = settings_[1] = 0;
    for (std::uint32_t& g : gates_)
        g = 0;
    lines();
}

void Dmac::lines() {
    std::uint32_t levels = 0;
    for (std::size_t c = 0; c < channels_.size(); c++)
        if (channels_[c].interrupt)
            levels |= 1u << (channels_.size() == 16 ? c / 4 : c);
    const std::uint32_t changed = levels ^ levels_;
    levels_ = levels;
    for (unsigned line = 0; line < 4; line++)
        if ((changed >> line & 1) && on_interrupt)
            on_interrupt(line, levels >> line & 1);
}

void Dmac::stop(const Tag& tag, const char* why) {
    char text[160];
    std::snprintf(text, sizeof text, "%s: command 0x%08x, from 0x%08x to 0x%08x, length 0x%08x: %s", name(),
                  static_cast<unsigned>(tag.command), static_cast<unsigned>(tag.src), static_cast<unsigned>(tag.dst),
                  static_cast<unsigned>(tag.length), why);
    diag_.stop("unknown dma operation", text);
}

bool Dmac::run(Channel& channel, const Tag& tag) {
    const std::uint32_t what = tag.command & ~kIgnored;
    if (tag.length & ~kLength)
        return stop(tag, "addresses that wrap are not modelled"), false;
    Bytes data(tag.length);
    if (what == 0x00) {
        if (!bus_.read_block(tag.src, data))
            return stop(tag, "its source is not all memory"), false;
    } else if (what == 0x0C) {
        for (std::size_t i = 0; i < data.size(); i++)
            data[i] = static_cast<std::uint8_t>(channel.fill >> 8 * (i & 3));
    } else if (what == 0x04 && random_) {
        data = random_->bytes(tag.length);
    } else {
        return stop(tag, "only a copy, a fill and random numbers are modelled"), false;
    }
    if (!bus_.write_block(tag.dst, data))
        return stop(tag, "its target is not all memory"), false;
    if (tag.command & kInterrupt)
        channel.interrupt |= 1;
    return true;
}

bool Dmac::paced(const Tag& tag) { return channels_.size() == 16 && (tag.command & kAsks); }

// What the sound devices play goes nowhere, and what they record is silence.
bool Dmac::sound(const Tag& tag) {
    const std::uint32_t length = tag.length & kLength, from = tag.length >> 24 & 0xF, to = tag.length >> 28;
    if ((tag.command & ~kIgnored & ~kAsks) || (from && from != kWraps) || (to && to != kWraps) ||
        (from && !sound_port(tag.src)) || (to && !sound_port(tag.dst)) || (!from && !to) || !length)
        return stop(tag, "only what the sound devices ask for is modelled"), false;
    Bytes data(length);
    if (!from && !bus_.read_block(tag.src, data))
        return stop(tag, "its source is not all memory"), false;
    if (!to && !bus_.write_block(tag.dst, Bytes(length)))
        return stop(tag, "its target is not all memory"), false;
    return true;
}

void Dmac::start(Channel& channel, const Tag& tag) {
    const Picoseconds from = channel.event ? channel.ends : now_(), clock = scheduler_.now();
    channel.ends = from + (tag.length & kLength) * kSoundByte;
    channel.event = scheduler_.schedule(std::max(channel.ends, clock) - clock, [this, &channel, tag] {
        if (!sound(tag))
            return;
        if (tag.command & kInterrupt)
            channel.interrupt |= 1;
        std::uint32_t next = kEnd;
        std::uint8_t word[4];
        // It may have been added while this one was going on.
        if (bus_.read_block((channel.current & ~std::uint32_t{0x1F}) + 0x1C, word))
            next = rd32(ByteSpan(word, sizeof word), 0);
        chain(channel, next);
        lines();
    });
    if (on_alarm_set)
        on_alarm_set();
}

// Bit 0 of a tag's address is set by the driver; it looks for the address as it wrote it.
void Dmac::chain(Channel& channel, std::uint32_t first) {
    unsigned tags = 0;
    for (std::uint32_t at = first; at != kEnd; tags++) {
        std::uint8_t raw[0x20];
        Tag tag;
        if (tags == kLongestChain || !bus_.read_block(at & ~std::uint32_t{0x1F}, raw)) {
            tag.next = at;
            return stop(tag, "a chain that does not end, or a tag that is not in memory");
        }
        const ByteSpan bytes(raw, sizeof raw);
        tag = Tag{rd32(bytes, 0), rd32(bytes, 4), rd32(bytes, 8), rd32(bytes, 12), rd32(bytes, 16), rd32(bytes, 20), rd32(bytes, 24), rd32(bytes, 28)};
        channel.current = at;
        if (paced(tag))
            return start(channel, tag);
        if (!run(channel, tag))
            break;
        at = tag.next;
    }
    channel.event = 0;
}

std::uint32_t Dmac::read(Addr offset, unsigned size) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    if (offset < 0x80 * channels_.size()) {
        const Channel& c = channels_[offset / 0x80];
        switch (offset % 0x80) {
        case 0x00: return c.tag.src;
        case 0x04: return c.tag.dst;
        case 0x08: return c.tag.length;
        case 0x0C: return c.tag.command;
        case 0x10: return c.tag.key;
        case 0x14: return c.tag.iv;
        case 0x18: return c.tag.block;
        case 0x1C: case 0x24: return c.event ? 1 : 0;  // never failed
        case 0x28: return c.interrupt;
        case 0x2C: return c.coherency;
        case 0x30: return c.iv_coherency;
        case 0x34: return c.fill;
        case 0x3C:
            if (random_)
                return rd32(random_->bytes(4), 0);
            break;
        case 0x40: case 0x44: case 0x48: return 0;
        case 0x4C: return c.current;
        default: break;
        }
    } else if (offset == common_ || offset == common_ + 4) {
        return settings_[(offset - common_) / 4];
    } else if (channels_.size() == 16 && offset >= 0x900 && offset < 0x940) {
        if (offset & 4)
            return gates_[(offset - 0x900) / 8];
        std::uint32_t active = 0;
        const unsigned group = (offset - 0x900) / 8;
        for (unsigned c = 0; group < 4 && c < 4; c++)
            active |= (channels_[4 * group + c].interrupt ? 1u : 0u) << (4 * group + c);
        return active;
    }
    throw UnmappedOffset(name(), offset);
}

void Dmac::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    if (offset < 0x80 * channels_.size()) {
        Channel& c = channels_[offset / 0x80];
        switch (offset % 0x80) {
        case 0x00: c.tag.src = value; return;
        case 0x04: c.tag.dst = value; return;
        case 0x08: c.tag.length = value; return;
        case 0x0C: c.tag.command = value; return;
        case 0x10: c.tag.key = value; return;
        case 0x14: c.tag.iv = value; return;
        case 0x18: c.tag.block = value; return;
        case 0x1C:
            cancel(c);
            if ((value & 1) && paced(c.tag))
                stop(c.tag, "what a device asks for is modelled in a chain only");
            else if (value & 1)
                run(c, c.tag);
            return lines();
        case 0x20:
            cancel(c);
            chain(c, value);
            return lines();
        case 0x28: c.interrupt &= ~value; return lines();
        case 0x2C: c.coherency = value; return;
        case 0x30: c.iv_coherency = value; return;
        case 0x34: c.fill = value; return;
        default: break;
        }
    } else if (offset == common_ || offset == common_ + 4) {
        settings_[(offset - common_) / 4] = value;
        return;
    } else if (channels_.size() == 16 && offset >= 0x900 && offset < 0x940 && (offset & 4)) {
        gates_[(offset - 0x900) / 8] = value;
        return;
    } else if (random_ && offset >= 0x200 && offset < 0x300 && !(offset & 0x40)) {
        return;  // keys, for the operations that are not modelled
    }
    throw UnmappedOffset(name(), offset);
}

}  // namespace vitaemu
