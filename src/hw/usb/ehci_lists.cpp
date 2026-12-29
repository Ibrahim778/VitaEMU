#include "hw/usb/ehci_lists.h"

#include <algorithm>
#include <format>
#include <string>

namespace vitaemu {

namespace {

// A link pointer; a queue head's characteristics; a transfer descriptor's token.
constexpr std::uint32_t kEnd = 1, kAddress = ~0x1Fu, kReservedInLink = 0x18, kReservedInNext = 0x1E;
constexpr std::uint32_t kTypeIsochronous = 0, kTypeQueueHead = 1, kTypeSplit = 2;
constexpr std::uint32_t kHighSpeed = 2, kToggleFromTransfer = 0x4000, kListHead = 0x8000, kInactivate = 0x80,
                        kControlFlag = 0x08000000;
constexpr std::uint32_t kPing = 0x01, kTransactionError = 0x08, kHalted = 0x40, kActive = 0x80, kOnComplete = 0x8000,
                        kToggle = 0x80000000;
constexpr std::uint32_t kOut = 0, kIn = 1, kSetup = 2;
constexpr std::uint32_t kPage = 0x1000, kPages = 5;
constexpr unsigned kRing = 256;  // more queue heads than this and the ring does not come round

// The words of a queue head: its link, characteristics, capabilities and current descriptor,
// then the overlay, which begins like a transfer descriptor.
enum { kLink, kCharacteristics, kCapabilities, kCurrent, kNext, kAlternate, kToken, kBuffer };

std::uint32_t bytes_of(std::uint32_t token) { return token >> 16 & 0x7FFF; }

[[noreturn]] void fault(const std::string& why, std::uint32_t value) {
    throw EhciFault(std::format("{} (0x{:08x})", why, value));
}

[[noreturn]] void lost(Addr at) { throw EhciHostError(std::format("a list leads outside memory (0x{:08x})", at)); }

}  // namespace

template <std::size_t N>
std::array<std::uint32_t, N> EhciLists::words(Addr at) const {
    std::array<std::uint8_t, 4 * N> raw{};
    if (!memory_.read_block(at, raw))
        lost(at);
    std::array<std::uint32_t, N> out{};
    for (std::size_t i = 0; i < N; i++)
        out[i] = rd32(raw, 4 * i);
    return out;
}

void EhciLists::store(Addr at, std::uint32_t value) {
    const std::array<std::uint8_t, 4> raw{static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                                          static_cast<std::uint8_t>(value >> 16),
                                          static_cast<std::uint8_t>(value >> 24)};
    if (!memory_.write_block(at, raw))
        lost(at);
}

// Round and round, one packet for each queue head in turn, until nothing answers or the microframe is full.
void EhciLists::asynchronous(Addr head, UsbLink* device, Pass& pass) {
    for (unsigned before = pass.left + 1; pass.left && pass.left != before;) {
        before = pass.left;
        Addr at = head;
        bool marked = false;
        unsigned count = 0;
        do {
            if (++count > kRing)
                fault("the asynchronous ring does not come round", head);
            const auto first = words<2>(at);
            marked |= (first[kCharacteristics] & kListHead) != 0;
            serve(at, false, device, pass);
            const std::uint32_t link = first[kLink];
            if (link & (kEnd | kReservedInLink) || (link >> 1 & 3) != kTypeQueueHead)
                fault("a wrong link in the asynchronous ring", link);
            at = link & kAddress;
        } while (at != head);
        if (!marked)
            fault("the asynchronous ring has no head", head);
    }
}

void EhciLists::periodic(Addr entry, UsbLink* device, Pass& pass) {
    std::uint32_t link = words<1>(entry)[0];
    for (unsigned count = 0; !(link & kEnd); count++) {
        if (count == kRing)
            fault("a chain of the periodic list does not end", entry);
        if (link & kReservedInLink)
            fault("a wrong link in the periodic list", link);
        const Addr at = link & kAddress;
        switch (link >> 1 & 3) {
        case kTypeQueueHead:
            serve(at, true, device, pass);
            link = words<1>(at)[0];
            break;
        case kTypeIsochronous: {
            const auto itd = words<9>(at);
            for (unsigned i = 1; i <= 8; i++) {
                if (itd[i] & 0x80000000)
                    fault("an active isochronous descriptor (iTD)", at);
            }
            link = itd[0];
            break;
        }
        case kTypeSplit: {
            const auto sitd = words<4>(at);
            if (sitd[3] & kActive)
                fault("an active split isochronous descriptor (siTD)", at);
            link = sitd[0];
            break;
        }
        default: fault("a frame span traversal node (FSTN)", at);
        }
    }
}

// One packet's worth of a queue head: takes up the next descriptor if it has none.
void EhciLists::serve(Addr at, bool periodic, UsbLink* device, Pass& pass) {
    auto head = words<12>(at);
    const auto before = head;
    if (head[kToken] & kHalted || pass.left < cost(head[kCharacteristics] >> 16 & 0x7FF))
        return;
    if (!(head[kToken] & kActive)) {
        // After a short packet the other way, if there is one.
        const bool alternate = bytes_of(head[kToken]) && !(head[kAlternate] & kEnd);
        const std::uint32_t next = head[alternate ? kAlternate : kNext];
        if (next & kEnd)
            return;
        if (!alternate && next & kReservedInNext)
            fault("unknown bits in a queue head's next pointer", next);
        const auto transfer = words<8>(next & kAddress);
        const std::uint32_t token = transfer[2];
        if (!(token & kActive))
            return;
        for (unsigned i = 0; i < 2; i++) {
            if (!(transfer[i] & kEnd) && transfer[i] & kReservedInNext)
                fault("unknown bits in a transfer descriptor's next pointer", transfer[i]);
        }
        const std::uint32_t page = token >> 12 & 7;
        const std::uint32_t offset = transfer[3] & (kPage - 1);
        if (page >= kPages)
            fault("an impossible page in a transfer descriptor", token);
        if (bytes_of(token) > (kPages - page) * kPage - offset)
            fault("an impossible length in a transfer descriptor", token);
        // The toggle and the ping state are the queue head's to keep.
        std::uint32_t keep = head[kCharacteristics] & kToggleFromTransfer ? 0 : kToggle;
        keep |= periodic ? 0 : kPing;
        head[kCurrent] = next & kAddress;
        std::ranges::copy(transfer, head.begin() + kNext);
        head[kToken] = (token & ~keep) | (before[kToken] & keep);
    }
    transact(head, periodic, device, pass);
    if (head == before)
        return;
    for (unsigned i = kCurrent; i < head.size(); i++)
        store(at + 4 * i, head[i]);
    if (!(head[kToken] & kActive))
        store(head[kCurrent] + 8, head[kToken]);
}

// Copies at the overlay's place in its pages and moves it on.
void EhciLists::buffer(std::array<std::uint32_t, 12>& head, std::uint8_t* data, std::uint32_t size, bool to_memory) {
    std::uint32_t page = head[kToken] >> 12 & 7;
    std::uint32_t offset = head[kBuffer] & (kPage - 1);
    while (size) {
        if (page >= kPages)
            fault("a transfer past its last page", head[kToken]);
        const Addr at = (head[kBuffer + page] & ~(kPage - 1)) | offset;
        const std::uint32_t part = std::min(size, kPage - offset);
        if (!(to_memory ? memory_.write_block(at, {data, part}) : memory_.read_block(at, {data, part})))
            fault("a transfer's buffer is outside memory", at);
        data += part;
        size -= part;
        offset += part;
        if (offset == kPage) {
            offset = 0;
            page++;
        }
    }
    head[kToken] = (head[kToken] & ~0x7000u) | page << 12;
    head[kBuffer] = (head[kBuffer] & ~(kPage - 1)) | offset;
}

void EhciLists::transact(std::array<std::uint32_t, 12>& head, bool periodic, UsbLink* device, Pass& pass) {
    const std::uint32_t what = head[kCharacteristics];
    const std::uint32_t token = head[kToken];
    const unsigned endpoint = what >> 8 & 0xF;
    const unsigned largest = what >> 16 & 0x7FF;
    if ((what >> 12 & 3) != kHighSpeed || head[kCapabilities] & 0xFF00)
        fault("a split transaction (a full or low speed queue head)", what);
    if (what & (kInactivate | kControlFlag) || !(head[kCapabilities] >> 30))
        fault("impossible bits in a queue head", what);
    if (periodic && !(head[kCapabilities] & 0xFF))
        fault("an interrupt queue head without a microframe to run in", head[kCapabilities]);
    if (!largest || largest > (periodic ? 1024u : 512u))
        fault("an impossible packet size", what);
    const std::uint32_t pid = token >> 8 & 3;
    const std::uint32_t left = bytes_of(token);
    if (pid > kSetup || (pid == kSetup && (endpoint || left != 8 || largest < 8)))
        fault("a bad PID, or a SETUP that is none", token);

    bool finished = false;
    bool small = false;
    const auto advance = [&](std::uint32_t moved) {
        head[kToken] = (head[kToken] & ~0x7FFF0000u) | (left - moved) << 16;
        head[kToken] ^= kToggle;
    };
    UsbLink::Answer answer = UsbLink::Answer::Ack;
    node_.link = device;
    UsbNode* const node = node_.find(what & 0x7F);
    if (!node) {
        // No answer: the error count runs down, unless it began at 0.
        pass.left -= cost(0);
        pass.moved = true;
        head[kToken] |= kTransactionError;
        if (const std::uint32_t errors = token >> 10 & 3) {
            head[kToken] -= 1u << 10;
            if (errors == 1) {
                head[kToken] = (head[kToken] & ~kActive) | kHalted;
                finished = true;
            }
        }
    } else {
        Bytes data;
        node->expect({.left = left, .largest = largest});
        if (pid == kIn) {
            answer = node->in(endpoint, data);
            if (answer == UsbLink::Answer::Ack) {
                if (data.size() > largest || data.size() > left)
                    fault("the device sent more than there is room for", static_cast<std::uint32_t>(data.size()));
                buffer(head, data.data(), static_cast<std::uint32_t>(data.size()), true);
                advance(static_cast<std::uint32_t>(data.size()));
                small = data.size() < largest && left > data.size();
                finished = small || left == data.size();
            }
        } else {
            data.resize(std::min<std::uint32_t>(left, largest));
            auto moved = head;
            buffer(moved, data.data(), static_cast<std::uint32_t>(data.size()), false);
            if (pid == kSetup) {
                answer = node->setup(std::span<const std::uint8_t, 8>(data.data(), 8));
            } else {
                answer = node->out(endpoint, data);
            }
            if (answer == UsbLink::Answer::Ack) {
                head = moved;
                head[kToken] &= ~kPing;
                advance(static_cast<std::uint32_t>(data.size()));
                finished = left == data.size();
            } else if (answer == UsbLink::Answer::Nak && pid == kOut && !periodic) {
                head[kToken] |= kPing;  // a bulk or control OUT asks first from now on
            }
        }
        if (answer == UsbLink::Answer::Nak)
            return;
        pass.left -= cost(answer == UsbLink::Answer::Ack ? data.size() : 0);
        pass.moved = true;
        if (answer == UsbLink::Answer::Stall) {
            head[kToken] = (head[kToken] & ~kActive) | kHalted;
            finished = true;
        } else if (finished) {
            head[kToken] &= ~kActive;
        }
    }
    if (!finished)
        return;
    if (head[kToken] & kHalted)
        pass.status |= kFailed;
    if (head[kToken] & kOnComplete || small)
        pass.status |= kTransferred;
}

}  // namespace vitaemu
