#include "hw/venezia/venezia_model.h"

#include <cstdio>
#include <string>

namespace vitaemu {

namespace {
constexpr Addr kBack = 0x010, kRing = 0x110;  // a word for each slot
// The shared RAM: a word of state, then a slot of 0x100 bytes for each doorbell.
constexpr std::uint32_t kStart = 1, kReady = 8, kPoweredDown = 0x10000, kResumed = 0x80000;
constexpr Addr kCores = 4, kFirstSlot = 0x400, kSlotSize = 0x100;
constexpr Addr kCommand = 0x00, kArguments = 0x08, kResult = 0x18, kStatus = 0x1C;
constexpr std::uint32_t kTellDone = 0x10000, kStarted = 1, kDone = 2;
constexpr Addr kCodecMemory = 0x24, kAtrac9Memory = 0x6C;  // of the block a codec is called with
constexpr Addr kEchoSize = 0x08, kEchoMemory = 0x14;
// The firmware's own heap and the one it keeps for the ARM.
constexpr Addr kSystemHeap = 0x40960000, kKernelHeap = 0x40A00000;
constexpr std::uint32_t kSystemHeapSize = 0xA0000, kKernelHeapSize = 0x200000;
constexpr std::uint32_t kNoRoom = static_cast<std::uint32_t>(-10001), kNoArgument = static_cast<std::uint32_t>(-1001);

std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(v));
    return text;
}

constexpr std::uint32_t round_up(std::uint32_t size, std::uint32_t to) { return (size + to - 1) & ~(to - 1); }
}  // namespace

Addr VeneziaModel::Heap::allocate(std::uint32_t size) {
    for (auto range = free_.begin(); size && range != free_.end(); ++range) {
        const auto [at, room] = *range;
        if (room < size)
            continue;
        free_.erase(range);
        if (room > size)
            free_.emplace(at + size, room - size);
        return at;
    }
    return 0;
}

bool VeneziaModel::Heap::release(Addr at, std::uint32_t size) {
    if (!size || at < base_ || at - base_ > size_ || size > size_ - (at - base_))
        return false;
    auto next = free_.lower_bound(at);
    if (next != free_.end() && at + size > next->first)
        return false;  // some of it is free already
    if (next != free_.begin()) {
        const auto before = std::prev(next);
        if (before->first + before->second > at)
            return false;
        if (before->first + before->second == at) {
            at = before->first;
            size += before->second;
            free_.erase(before);
        }
    }
    if (next != free_.end() && at + size == next->first) {
        size += next->second;
        free_.erase(next);
    }
    free_.emplace(at, size);
    return true;
}

VeneziaModel::VeneziaModel(Bus& bus, Addr shared, Diagnostics& diag)
    : bus_(bus), shared_(shared), diag_(diag), heaps_{Heap(kSystemHeap, kSystemHeapSize), Heap(kKernelHeap, kKernelHeapSize)} {}

void VeneziaModel::reset() {
    held_ = true;
    running_ = false;
    for (Heap& h : heaps_)
        h.reset();
    for (unsigned slot = 0; slot < kSlots; slot++) {
        const bool was = back_[slot] != 0;
        back_[slot] = 0;
        if (was && on_interrupt)
            on_interrupt(slot, false);
    }
}

std::uint32_t VeneziaModel::word(Addr at) {
    std::uint8_t raw[4] = {};
    if (!bus_.read_block(at, raw))
        diag_.stop("venezia", "it is told of a word at " + hex32(static_cast<std::uint32_t>(at)) + ", where no memory is");
    return raw[0] | raw[1] << 8 | raw[2] << 16 | static_cast<std::uint32_t>(raw[3]) << 24;
}

void VeneziaModel::set_word(Addr at, std::uint32_t value) {
    const std::uint8_t raw[4] = {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                 static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
    if (!bus_.write_block(at, raw))
        diag_.stop("venezia", "it is to write a word at " + hex32(static_cast<std::uint32_t>(at)) + ", where no memory is");
}

void VeneziaModel::clear(Addr at, std::uint32_t size) {
    if (!bus_.write_block(at, Bytes(size)))
        diag_.stop("venezia", "it is to clear memory at " + hex32(static_cast<std::uint32_t>(at)) + ", where not all is memory");
}

void VeneziaModel::hold(bool held) {
    if (held == held_)
        return;
    held_ = held;
    running_ = false;
    if (held)
        return;
    const std::uint32_t state = word(shared_);
    if (state != kStart && state != kPoweredDown)
        return;  // no image was put there for it
    if (state == kStart)
        for (Heap& h : heaps_)
            h.reset();
    running_ = true;
    set_word(shared_, state == kStart ? kReady : kResumed);
    diag_.event(Channel::Event, "venezia: started; a model answers for its firmware");
}

std::uint32_t VeneziaModel::read(Addr offset, unsigned size) {
    if (size == 4 && !(offset & 3)) {
        if (offset >= kBack && offset < kBack + 4 * kSlots)
            return back_[(offset - kBack) / 4];
        if (offset >= kRing && offset < kRing + 4 * kSlots)
            return 0;  // taken as soon as it rings
    }
    throw UnmappedOffset(name(), offset);
}

void VeneziaModel::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && !(offset & 3)) {
        if (offset >= kBack && offset < kBack + 4 * kSlots) {  // ones clear
            const unsigned slot = (offset - kBack) / 4;
            const bool was = back_[slot] != 0;
            back_[slot] &= ~value;
            if (was && !back_[slot] && on_interrupt)
                on_interrupt(slot, false);
            return;
        }
        if (offset >= kRing && offset < kRing + 4 * kSlots)
            return ring((offset - kRing) / 4, value);
    }
    throw UnmappedOffset(name(), offset);
}

void VeneziaModel::ring(unsigned slot, std::uint32_t value) {
    if (!value)
        return;
    if (!running_ || slot > kSystemSlot)
        return diag_.stop("venezia", "doorbell " + std::to_string(slot) + " rings, and nobody is there to hear it");
    const Addr at = shared_ + kFirstSlot + kSlotSize * slot;
    const std::uint32_t command = word(at + kCommand);
    const unsigned function = command & (slot == kSystemSlot ? 0x1F : 0x1FF);
    std::array<std::uint32_t, 4> arguments;
    for (unsigned n = 0; n < 4; n++)
        arguments[n] = word(at + kArguments + 4 * n);
    const std::optional<std::uint32_t> result = slot == kSystemSlot ? system_call(function) : call(function, arguments);
    std::string text = (slot == kSystemSlot ? "system call " : "call ") + std::to_string(function);
    if (command & ~(0x1FFu | kTellDone) || !result)
        return diag_.stop("venezia", text + ", command word " + hex32(command) + ": the model of its firmware has no answer to it");
    diag_.event(Channel::Event, "venezia: " + text + " returned " + hex32(*result));
    set_word(at + kResult, *result);
    set_word(at + kStatus, word(at + kStatus) | kStarted | kDone);
    if (!(command & kTellDone) || !(value & 0xFFFF))
        return;
    back_[slot] |= value & 0xFFFF;
    if (on_interrupt)
        on_interrupt(slot, true);
}

VeneziaModel::Heap* VeneziaModel::heap(std::uint32_t kind) { return kind < heaps_.size() ? &heaps_[kind] : nullptr; }

// The performance counters: start, stop, reset and enable. None of them counts, so there is
// nothing to read (3).
std::optional<std::uint32_t> VeneziaModel::system_call(unsigned function) {
    return function <= 4 && function != 3 ? std::optional<std::uint32_t>(0) : std::nullopt;
}

// The memory a codec wants, asked for before it is used: the word of the answer, in the
// block the caller gives. 0: not such a call.
std::uint32_t VeneziaModel::codec_memory(unsigned function, std::uint32_t argument) {
    switch (function) {
    case 128: return 0x240;                          // ATRAC9
    case 176: return 0x5BC0;                         // MP3
    case 192: return argument ? 0x22680 : 0x15BC0;   // AAC, with and without spectral bands
    case 256: return 0x4440;                         // CELP
    case 264: return 0x1C040;
    case 272: return 0x6B40;                         // SILK
    case 280: return 0xDD40;
    default: return 0;
    }
}

std::optional<std::uint32_t> VeneziaModel::call(unsigned function, const std::array<std::uint32_t, 4>& arguments) {
    if (const std::uint32_t memory = codec_memory(function, arguments[1])) {
        if (!arguments[0])
            return kNoArgument;
        if (function == 128) {  // it gives its block's size there, and its memory further on
            set_word(arguments[0] + kCodecMemory, 0x80);
            set_word(arguments[0] + kAtrac9Memory, memory);
        } else {
            set_word(arguments[0] + kCodecMemory, memory);
        }
        return 0;
    }
    switch (function) {
    case 100:    // memory for a codec, cleared
    case 496:    // memory for the ARM
    case 498: {  // and memory that both see, which without caches is the same
        Heap* const from = heap(arguments[0]);
        if (!from)
            return std::nullopt;
        const std::uint32_t size = round_up(arguments[1], function == 498 ? 0x40 : 0x100);
        const Addr at = from->allocate(size);
        if (at && function == 100)
            clear(at, size);
        return static_cast<std::uint32_t>(at);
    }
    case 416:  // the echo canceller: its memory, then made, let go, made new and given a curve
        set_word(arguments[0] + kEchoMemory, 0xB740);
        return 0;
    case 417:
    case 418:
    case 419:
    case 421:
        return 0;
    case 420:  // 512 samples of the microphone, which stay as they are: nothing is heard twice
        set_word(arguments[0] + kEchoSize, 0x400);
        return 0;
    case 497:
    case 499: {
        Heap* const from = heap(arguments[0]);
        if (!from || !from->release(arguments[1], round_up(arguments[2], function == 499 ? 0x40 : 0x100)))
            return std::nullopt;
        return 0;
    }
    case 500:  // forget what the caches hold of a range
    case 505:  // how many cores run threads
    case 509:  // nothing
        if (function == 505 && arguments[0])
            set_word(shared_ + kCores, arguments[0]);
        return 0;
    case 503:  // a handle for the threads of the codecs, kept in a word of the ARM's
    case 504:
        if (!arguments[0])
            return kNoArgument;
        if (function == 504)
            set_word(arguments[0], 0);
        else if (!word(arguments[0])) {
            const Addr handle = heaps_[0].allocate(0x100);
            if (!handle)
                return kNoRoom;
            set_word(arguments[0], static_cast<std::uint32_t>(handle));
        }
        return 0;
    case 508:
        set_word(shared_, kPoweredDown);
        return 0;
    }
    return std::nullopt;
}

}  // namespace vitaemu
