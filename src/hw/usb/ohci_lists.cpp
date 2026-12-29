#include "hw/usb/ohci_lists.h"

#include <algorithm>
#include <format>
#include <string>

namespace vitaemu {

namespace {

// HcControl: which lists run.
constexpr std::uint32_t kRatio = 3, kPeriodicOn = 4, kControlOn = 0x10, kBulkOn = 0x20;
// The words of an ED, and its bits.
enum { kWhat, kTail, kHead, kNextEd };
constexpr std::uint32_t kLowSpeed = 0x2000, kSkip = 0x4000, kIsochronous = 0x8000;
constexpr std::uint32_t kHalted = 1, kCarry = 2, kPointer = ~0xFu;
// The words of a TD, and its bits.
enum { kControl, kBuffer, kNextTd, kBufferEnd };
constexpr std::uint32_t kRounding = 1u << 18, kToggle = 1u << 24, kOwnToggle = 1u << 25, kError = 1u << 26,
                        kErrors = 3u << 26, kCondition = 0xFu << 28;
enum Pid : std::uint32_t { kSetup, kOut, kIn };
// Condition codes.
constexpr std::uint32_t kStall = 4, kNotResponding = 5, kDataOverrun = 8, kDataUnderrun = 9;
// The communications area.
constexpr Addr kFrameNumber = 0x80, kDoneHead = 0x84;
constexpr std::uint32_t kPage = 0x1000;
constexpr unsigned kLongest = 256;  // more EDs than this and a list does not end

[[noreturn]] void fault(const std::string& why, std::uint32_t value) {
    throw OhciFault(std::format("{} (0x{:08x})", why, value));
}

// From the first byte to the last one, which may be in another page.
std::uint32_t bytes_left(const std::array<std::uint32_t, 4>& td) {
    const std::uint32_t from = td[kBuffer];
    const std::uint32_t to = td[kBufferEnd];
    if (!from)
        return 0;
    if ((from ^ to) & ~(kPage - 1))
        return kPage - from % kPage + to % kPage + 1;
    if (to + 1 < from)
        fault("a transfer that ends before it begins", from);
    return to + 1 - from;
}

}  // namespace

struct OhciLists::Round {
    List& list;
    bool on{}, begun = false, over = false;
    unsigned count = 0;
};

std::array<std::uint32_t, 4> OhciLists::words(Addr at) const {
    std::array<std::uint8_t, 16> raw{};
    if (!memory_.read_block(at, raw))
        fault("a list leads outside memory", at);
    return {rd32(raw, 0), rd32(raw, 4), rd32(raw, 8), rd32(raw, 12)};
}

void OhciLists::store(Addr at, std::uint32_t value) {
    const std::array<std::uint8_t, 4> raw{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                          static_cast<std::uint8_t>(value >> 16),
                                          static_cast<std::uint8_t>(value >> 24)};
    if (!memory_.write_block(at, raw))
        fault("a list leads outside memory", at);
}

void OhciLists::reset() {
    control = bulk = {};
    done_ = 0;
    done_in_ = kNobodyWaits;
}

std::uint32_t OhciLists::frame(Addr area, const Frame& frame, UsbNode& root) {
    store(area + kFrameNumber, frame.number & 0xFFFF);
    std::uint32_t status = 0;
    // What was done in the frames before is handed over now, once nobody asks for a delay any
    // more and software has taken the last.
    if (done_in_ && done_in_ != kNobodyWaits) {
        done_in_--;
    } else if (!done_in_ && frame.done_free) {
        store(area + kDoneHead, done_ | (frame.others ? 1 : 0));
        done_ = 0;
        done_in_ = kNobodyWaits;
        status = kDoneWritten;
    }
    room_ = kFrameBytes;
    full_ = false;
    if (frame.switches & kPeriodicOn)
        periodic(words(area + 4 * (frame.number % 32 & ~3u))[frame.number % 4], root);
    if (full_)
        status |= kOverrun;
    nonperiodic(frame.switches, root);
    return status;
}

// One packet for each ED of this frame's chain.
void OhciLists::periodic(std::uint32_t at, UsbNode& root) {
    for (unsigned count = 0; at & kPointer && !full_; count++) {
        if (count == kLongest)
            fault("a chain of the periodic list does not end", at);
        Ed ed = words(at & kPointer);
        if (has_work(ed))
            serve(at & kPointer, ed, root);
        at = ed[kNextEd];
    }
}

// The control and bulk lists, 1 to 4 control EDs for each bulk ED, again and again until nothing moves or the frame is
// full.
void OhciLists::nonperiodic(std::uint32_t switches, UsbNode& root) {
    do {
        moved_ = false;
        Round first{control, (switches & kControlOn) != 0};
        Round second{bulk, (switches & kBulkOn) != 0};
        for (bool any = true; any && !full_;) {
            any = false;
            for (unsigned i = 0; i <= (switches & kRatio); i++)
                any |= step(first, root);
            any |= step(second, root);
        }
    } while (moved_ && !full_);
}

// Serves the next ED of a list that has work; those without do not count for the ratio. A list
// begins again only if "filled" says that there is something in it.
bool OhciLists::step(Round& round, UsbNode& root) {
    List& list = round.list;
    while (round.on && !round.over && !full_) {
        if (!list.current) {
            if (!round.begun && list.filled)
                list.current = list.head;
            round.over = !list.current;
            round.begun = true;
            if (round.over)
                break;
            list.filled = false;
        }
        if (++round.count > kLongest)
            fault("a list of the control or bulk transfers does not end", list.head);
        Ed ed = words(list.current);
        const bool work = has_work(ed);
        if (work) {
            list.filled = true;
            serve(list.current, ed, root);
            if (full_)
                break;  // its turn is the first of the next frame
        }
        list.current = ed[kNextEd] & kPointer;
        if (work)
            return true;
    }
    return false;
}

bool OhciLists::has_work(const Ed& ed) {
    return !(ed[kWhat] & kSkip) && !(ed[kHead] & kHalted) && ((ed[kHead] ^ ed[kTail]) & kPointer);
}

// Moves `size` bytes at the TD's place in its one or two pages; the answer is the place behind them.
std::uint32_t OhciLists::copy(const Td& td, std::uint8_t* data, std::uint32_t size, bool to_memory) {
    std::uint32_t at = td[kBuffer];
    while (size) {
        const std::uint32_t part = std::min(size, kPage - at % kPage);
        if (!(to_memory ? memory_.write_block(at, {data, part}) : memory_.read_block(at, {data, part})))
            fault("a transfer's buffer is outside memory", at);
        data += part;
        size -= part;
        at += part;
        if (at % kPage == 0)
            at = td[kBufferEnd] & ~(kPage - 1);
    }
    return at;
}

// One packet of the ED's first transfer.
void OhciLists::serve(Addr at, Ed& ed, UsbNode& root) {
    const std::uint32_t what = ed[kWhat];
    const std::uint32_t largest = what >> 16 & 0x7FF;
    const unsigned endpoint = what >> 7 & 0xF;
    const bool low = what & kLowSpeed;
    if (what & kIsochronous)
        fault("an isochronous transfer", at);
    if (!largest || largest > (low ? 8u : 64u))
        fault("an impossible packet size", what);
    const Addr td_at = ed[kHead] & kPointer;
    Td td = words(td_at);
    const std::uint32_t direction = what >> 11 & 3;
    const std::uint32_t pid = direction == 1 || direction == 2 ? direction : td[kControl] >> 19 & 3;
    const std::uint32_t left = bytes_left(td);
    if (pid > kIn || (pid == kSetup && left != 8))
        fault("a bad PID, or a SETUP that is none", td[kControl]);

    const auto cost = [&](std::uint32_t data) { return (data + kPacketBytes) * (low ? 8 : 1); };
    const std::uint32_t size = pid == kIn ? largest : std::min(left, largest);
    if (cost(size) > room_) {
        full_ = true;
        return;
    }

    Bytes data;
    UsbNode* node = root.find(what & 0x7F);
    if (node && (node->link->speed() == UsbLink::Speed::Low) != low)
        node = nullptr;  // it does not understand the packet
    UsbLink::Answer answer = UsbLink::Answer::Ack;
    std::uint32_t condition = 0;
    std::uint32_t moved = 0;
    std::uint32_t end = td[kBuffer];
    if (node)
        node->expect({.left = left, .largest = largest});
    if (!node) {
        condition = kNotResponding;
    } else if (pid == kIn) {
        answer = node->in(endpoint, data);
        moved = static_cast<std::uint32_t>(data.size());
        if (answer == UsbLink::Answer::Ack && (moved > largest || moved > left)) {
            condition = kDataOverrun;
            moved = std::min(left, largest);
        }
        if (answer == UsbLink::Answer::Ack && moved)
            end = copy(td, data.data(), moved, true);
    } else {
        data.resize(size);
        end = copy(td, data.data(), size, false);
        moved = size;
        answer =
            pid == kSetup ? node->setup(std::span<const std::uint8_t, 8>(data.data(), 8)) : node->out(endpoint, data);
    }
    room_ -= cost(moved);
    if (answer == UsbLink::Answer::Nak)
        return;
    moved_ = true;
    if (answer == UsbLink::Answer::Stall)
        condition = kStall;

    if (condition == kNotResponding && (td[kControl] & kErrors) != 2 * kError) {
        td[kControl] += kError;  // twice more
        store(td_at, td[kControl]);
        return;
    }
    if (!condition) {
        const bool all = moved == left;
        const bool small = pid == kIn && moved < largest && !all;
        // The toggle for the next packet: the TD's own once it has moved anything, until then maybe the ED's.
        const bool toggle = td[kControl] & kOwnToggle ? td[kControl] & kToggle : ed[kHead] & kCarry;
        td[kControl] = (td[kControl] & ~(kErrors | kToggle)) | kOwnToggle | (toggle ? 0 : kToggle);
        td[kBuffer] = all ? 0 : end;
        if (!all && !small) {
            store(td_at, td[kControl]);
            store(td_at + 4 * kBuffer, td[kBuffer]);
            return;
        }
        if (small && !(td[kControl] & kRounding))
            condition = kDataUnderrun;
    }
    td[kControl] = (td[kControl] & ~kCondition) | condition << 28;
    retire(at, ed, td_at, td);
}

// A TD that is over goes from its ED to the head of the done queue. After an error the ED stands still.
void OhciLists::retire(Addr at, Ed& ed, Addr td_at, const Td& td) {
    const bool failed = td[kControl] & kCondition;
    std::uint32_t carry = ed[kHead] & kCarry;
    if (td[kControl] & kOwnToggle)
        carry = td[kControl] & kToggle ? kCarry : 0;
    ed[kHead] = (td[kNextTd] & kPointer) | carry | (failed ? kHalted : 0);
    store(at + 4 * kHead, ed[kHead]);
    store(td_at, td[kControl]);
    store(td_at + 4 * kBuffer, td[kBuffer]);
    store(td_at + 4 * kNextTd, done_);
    done_ = td_at;
    done_in_ = std::min<unsigned>(done_in_, failed ? 0 : td[kControl] >> 21 & 7);
}

}  // namespace vitaemu
