#include "hw/devkit/debug_sdio.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace vitaemu {

namespace {
// The card's information valid, the mailboxes of each channel, which channels interrupt,
// the information itself, and a window each way for each channel.
constexpr Addr kValid = 0x40, kMailboxes = 0x100, kStride = 0x10, kStatus = 8, kPending = 0x140, kInformation = 0x400,
               kToKit = 0x800, kFromKit = 0xC00, kWindow = 0x100;
constexpr Addr kReply = 0x10, kInlineData = 0x20;
constexpr std::size_t kInlineMost = 0xE0;
// What the kit writes to a channel's control: a mail each.
constexpr std::uint32_t kDescriptor = 0x2, kData = 0x4, kSendIt = 0x20000, kTaken = 0x40000;
// The status bits it waits for: the first part of a message, a descriptor, data; its own
// descriptor accepted and its own data taken.
constexpr std::uint32_t kFirst = 0x1, kTheirDescriptor = 0x2, kTheirData = 0x4, kAccepted = 0x20000, kEmptied = 0x40000;
constexpr std::uint32_t kByDma = 0x1, kInline = 0x2;  // of a descriptor's flags
}  // namespace

DebugSdio::DebugSdio(unsigned function, unsigned channels, Diagnostics& diag)
    : name_("debug sdio " + std::to_string(function)),
      has_fifo_(function == 1),
      channels_(channels),
      diag_(diag),
      memory_(kSize) {
    if (channels > channel_.size())
        throw std::out_of_range("DebugSdio: more channels than 4");
}

void DebugSdio::reset() {
    for (unsigned n = 0; n < channels_; n++) {
        set_status(n, 0);
        channel_[n] = Channel{};
    }
    std::ranges::fill(memory_, std::uint8_t{0});
}

void DebugSdio::stop(unsigned n, const std::string& why) {
    diag_.stop("debug sdio", name_ + " channel " + std::to_string(n) + ": " + why);
}

void DebugSdio::set_status(unsigned n, std::uint32_t status) {
    Channel& c = channel_[n];
    c.status = status;
    const bool level = (status & 0xFFFF) != 0;
    if (level != c.line) {
        c.line = level;
        if (on_interrupt)
            on_interrupt(n, level);
    }
}

bool DebugSdio::storage(Addr offset, unsigned size) const {
    if ((size != 1 && size != 2 && size != 4) || offset % size)
        return false;
    return (offset >= kValid && offset < kValid + 4) || (offset >= kInformation && offset < kToKit) ||
           (offset >= kToKit && offset < kToKit + kWindow * channels_) ||
           (offset >= kFromKit && offset < kFromKit + kWindow * channels_);
}

std::uint32_t DebugSdio::read(Addr offset, unsigned size) {
    if (storage(offset, size)) {
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; i++)
            value |= std::uint32_t{memory_[offset + i]} << 8 * i;
        return value;
    }
    if (size == 4 && offset == kPending) {
        std::uint32_t pending = 0;
        for (unsigned n = 0; n < channels_; n++)
            pending |= std::uint32_t{channel_[n].line} << n;
        return pending;
    }
    if (size == 4 && offset >= kMailboxes && offset < kMailboxes + kStride * channels_) {
        const Channel& c = channel_[(offset - kMailboxes) / kStride];
        if (offset % kStride == 0)
            return c.control;
        if (offset % kStride == kStatus)
            return c.status;
    }
    throw UnmappedOffset(name(), offset);
}

void DebugSdio::write(Addr offset, unsigned size, std::uint32_t value) {
    if (storage(offset, size)) {
        for (unsigned i = 0; i < size; i++)
            memory_[offset + i] = static_cast<std::uint8_t>(value >> 8 * i);
        return;
    }
    if (size == 4 && offset >= kMailboxes && offset < kMailboxes + kStride * channels_) {
        const unsigned n = (offset - kMailboxes) / kStride;
        if (offset % kStride == 0) {
            mail(n, value);
            return;
        }
        if (offset % kStride == kStatus) {
            set_status(n, channel_[n].status & ~value);
            return;
        }
    }
    throw UnmappedOffset(name(), offset);
}

// The host of the card takes a mail as it is written, so control reads 0 again: except
// for data it is still to get by DMA.
void DebugSdio::mail(unsigned n, std::uint32_t bit) {
    Channel& c = channel_[n];
    switch (bit) {
    case kDescriptor:
        if (c.in != In::Nothing) {
            stop(n, "a descriptor before the last message was whole");
            return;
        }
        descriptor(n);
        return;
    case kData:
        if (c.in == In::Fifo) {
            c.control = kData;
            return;
        }
        if (c.in != In::Pieces) {
            stop(n, "data without a descriptor");
            return;
        }
        set_status(n, c.status | kEmptied);
        take(n, sub(memory_, kFromKit + kWindow * n, std::min<std::size_t>(c.left, kWindow)));
        return;
    case kSendIt:
        if (c.out != Out::Offered) {
            stop(n, "a reply, and nothing was offered");
            return;
        }
        if (rd32(memory_, kToKit + kWindow * n + kReply + 8) & kByDma) {
            if (!has_fifo_) {
                stop(n, "a reply that asks for DMA, and this function has no FIFO");
                return;
            }
            c.out = Out::Fifo;
            set_status(n, c.status | kTheirData);
            return;
        }
        c.out = Out::Pieces;
        next_piece(n);
        return;
    case kTaken:
        if (c.out == Out::Pieces && c.sent < c.queue.front().size()) {
            next_piece(n);
            return;
        }
        if (c.out != Out::Pieces && c.out != Out::Inline) {
            stop(n, "data taken, and none was given");
            return;
        }
        c.queue.pop_front();
        c.out = Out::Nothing;
        start_next(n);
        return;
    default: {
        stop(n, "a mail that is not one of the four");
        return;
    }
    }
}

void DebugSdio::descriptor(unsigned n) {
    Channel& c = channel_[n];
    const Addr at = kFromKit + kWindow * n;
    const std::uint32_t size = rd32(memory_, at + 4);
    const std::uint32_t flags = rd32(memory_, at + 8);
    if (flags & ~(kByDma | kInline)) {
        stop(n, "unknown flags of a descriptor: " + std::to_string(flags));
        return;
    }
    if (!size || size > deci4p::kLargest || ((flags & kInline) && size > kInlineMost)) {
        stop(n, "a descriptor of " + std::to_string(size) + " bytes");
        return;
    }
    c.left = size;
    if (flags & kInline) {
        set_status(n, c.status | kEmptied);
        take(n, sub(memory_, at + kInlineData, size));
        return;
    }
    c.in = flags & kByDma ? In::Fifo : In::Pieces;
    set_status(n, c.status | kAccepted);
}

// The kit writes a packet in as many transfers as it likes; its header says how long it is.
void DebugSdio::take(unsigned n, ByteSpan bytes) {
    Channel& c = channel_[n];
    c.packet.insert(c.packet.end(), bytes.begin(), bytes.end());
    c.left -= bytes.size();
    if (c.left)
        return;
    c.in = In::Nothing;
    c.control = 0;
    const std::size_t size = c.packet.size() < 4 ? 0 : deci4p::size_of(c.packet);
    if (size < deci4p::kHeader || size > deci4p::kLargest || c.packet[3] != deci4p::kVersion ||
        c.packet.size() > size) {
        stop(n, "what the kit sent is not a DECI4P packet: " + std::to_string(c.packet.size()) + " bytes");
        return;
    }
    if (c.packet.size() < size)
        return;
    const Bytes whole = std::exchange(c.packet, {});
    if (on_message)
        on_message(n, whole);
}

void DebugSdio::fifo_write(ByteSpan data) {
    for (unsigned n = 0; n < channels_; n++) {
        if (channel_[n].in == In::Fifo && channel_[n].control == kData) {
            take(n, data.first(std::min(data.size(), channel_[n].left)));
            return;
        }
    }
    stop(0, "DMA into the FIFO, and no channel waits for data");
}

// The kit does not say that it is done: the message has gone with its last byte.
std::optional<Bytes> DebugSdio::fifo_read(std::size_t size) {
    for (unsigned n = 0; n < channels_; n++) {
        Channel& c = channel_[n];
        if (c.out != Out::Fifo)
            continue;
        const Bytes& message = c.queue.front();
        const std::size_t there = std::min(size, message.size() - c.sent);
        const ByteSpan piece = ByteSpan(message).subspan(c.sent, there);
        Bytes data(piece.begin(), piece.end());
        data.resize(size);
        c.sent += there;
        if (c.sent == message.size()) {
            c.queue.pop_front();
            c.out = Out::Nothing;
            start_next(n);
        }
        return data;
    }
    stop(0, "DMA out of the FIFO, and no channel has asked for data");
    return std::nullopt;
}

std::size_t DebugSdio::waiting() const {
    std::size_t all = 0;
    for (const Channel& c : channel_)
        all += c.queue.size();
    return all;
}

void DebugSdio::send(unsigned channel, Bytes packet) {
    channel_.at(channel).queue.push_back(std::move(packet));
    start_next(channel);
}

void DebugSdio::start_next(unsigned n) {
    Channel& c = channel_[n];
    if (c.out != Out::Nothing || c.queue.empty())
        return;
    const Bytes& message = c.queue.front();
    const Addr at = kToKit + kWindow * n;
    const bool here = message.size() <= kInlineMost;
    std::fill(memory_.begin() + at, memory_.begin() + at + kReply, std::uint8_t{0});
    wr32(memory_, at, static_cast<std::uint32_t>(message.size()));
    wr32(memory_, at + 4, here ? kInline : 0);
    c.sent = 0;
    if (here)
        std::ranges::copy(message, memory_.begin() + at + kInlineData);
    c.out = here ? Out::Inline : Out::Offered;
    set_status(n, c.status | kFirst | kTheirDescriptor | (here ? kTheirData : 0));
}

void DebugSdio::next_piece(unsigned n) {
    Channel& c = channel_[n];
    const Bytes& message = c.queue.front();
    const std::size_t size = std::min<std::size_t>(message.size() - c.sent, kWindow);
    std::ranges::copy(ByteSpan(message).subspan(c.sent, size), memory_.begin() + kToKit + kWindow * n);
    c.sent += size;
    set_status(n, c.status | kTheirData);
}

}  // namespace vitaemu
