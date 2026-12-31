#include "hw/usb/udc.h"

#include <algorithm>

namespace vitaemu {

namespace {
// The bridge.
constexpr Addr kDmaSummary = 0x004, kDmaEnable = 0x010, kDmaOn = 0x014, kEvents = 0x024, kEventsMask = 0x028,
               kBeforePhy0 = 0x02C, kBeforePhy1 = 0x030, kPower = 0x034, kBusState = 0x038;
// The UDC2.
constexpr Addr kAddress = 0x200, kFrame = 0x204, kTestMode = 0x208, kCommand = 0x20C, kSetup = 0x210, kStatus = 0x220,
               kEndpointStatus = 0x224, kEndpointMask = 0x228, kEndpointBank = 0x230, kBankEnd = 0x2B0;
constexpr Addr kPacketSize = 0x0, kEndpointState = 0x4, kDataSize = 0x8, kFifo = 0xC;
// The DMA of endpoint n is at kDmaBase + 0x100 * n; endpoint 0 has only its first and
// configuration registers, which the driver writes and nothing uses.
constexpr Addr kDmaBase = 0x400, kDmaEnd = 0xC00;
constexpr Addr kDmaPacket = 0x00, kDmaBusy = 0x04, kDmaControl = 0x08, kDmaPending = 0x0C, kDmaConfig = 0x10,
               kDmaDescriptor = 0x18, kDmaReceived = 0x28;
// Interrupts of 0x220; bits 8 to 15 there mask them.
constexpr std::uint32_t kSetupReceived = 0x01, kStatusNak = 0x02, kStatusDone = 0x04, kStartOfFrame = 0x10,
                        kEndpoint0 = 0x20;
// Events of 0x024 above them.
constexpr std::uint32_t kBusReset = 0x10000, kBusResetOver = 0x20000, kBusEvents = 0x70000, kOtherEvents = 0x380000;
// An endpoint's status: what the driver writes, and the states.
constexpr std::uint32_t kConfigBits = 0xC08C, kDirectionIn = 0x80, kDisabled = 0x100;
constexpr std::uint32_t kReady = 0, kStalled = 3, kInvalid = 7;
// DMA: what its interrupt register says, and the descriptors' control words.
constexpr std::uint32_t kDone = 0x001, kShort = 0x004, kDmaBits = 0x601FF;
constexpr std::uint32_t kStart = 1, kAbort = 2, kDmaConfigured = 0x10000;
constexpr std::uint32_t kInLast = 0x2C, kInMore = 0x20, kOutBulk = 0x0D, kOutOther = 0x0C, kEndedByEmpty = 0x40000;
constexpr std::uint32_t kLast = 0xFFFFFFFF;

std::string number(std::uint32_t value) { return std::to_string(value); }
}  // namespace

Udc::Udc(Bus& bus, Diagnostics& diag) : bus_(bus), diag_(diag) { reset(); }

void Udc::stop(const std::string& why) { diag_.stop("usb", std::string(name()) + ": " + why); }

void Udc::changed() {
    if (on_change)
        on_change();
}

void Udc::lines() {
    const bool level =
        (status_ & ~(mask_ >> 8) & 0xFF) || (events_ & kBusEvents) || (events_ & kOtherEvents & ~events_mask_);
    if (level != line_) {
        line_ = level;
        if (on_interrupt)
            on_interrupt(level);
    }
    bool dma = false;
    for (unsigned n = 1; n < kEndpoints; n++)
        dma |= dma_[n].pending && (dma_enable_ >> n & 1);
    dma &= (dma_on_ & 1) != 0;
    if (dma != dma_line_) {
        dma_line_ = dma;
        if (on_dma_interrupt)
            on_dma_interrupt(dma);
    }
}

void Udc::event(std::uint32_t bit) {
    (bit & 0xFF ? status_ : events_) |= bit;
    lines();
}

void Udc::clear_fifo() {
    to_host_.clear();
    from_host_.clear();
    in_ready_ = false;
}

// What only a host at the other end gives the controller.
void Udc::bus_state_gone() {
    bus_ready_ = false;
    address_ = speed_ = frame_ = status_ = events_ = 0;
    stage_ = Stage::Idle;
    setup_done_ = false;
    setup_ = {};
    clear_fifo();
}

void Udc::reset() {
    const bool was = pulled_up();
    pull_up_ = false;
    bus_state_gone();
    test_mode_ = mask_ = endpoint_status_ = endpoint_mask_ = events_mask_ = power_ = dma_enable_ = dma_on_ = 0;
    endpoint_ = {};
    for (unsigned n = 1; n < kEndpoints; n++)
        endpoint_[n].state = kInvalid;
    dma_ = {};
    lines();
    if (was)
        changed();
}

void Udc::set_cable(bool in) {
    if (in == cable_)
        return;
    const bool was = pulled_up();
    cable_ = in;
    if (!in)
        bus_state_gone();
    lines();
    if (was != pulled_up())
        changed();
}

// ---- registers

std::uint32_t Udc::status_of(const Endpoint& e) {
    return e.config | (e.disabled ? kDisabled : 0) | e.state << 9 | std::uint32_t{e.toggle} << 12;
}

std::uint32_t Udc::read(Addr offset, unsigned size) {
    if (offset >= kEndpointBank && offset < kBankEnd) {
        const unsigned n = (offset - kEndpointBank) / 0x10;
        const Addr reg = offset % 0x10;
        if (reg == kFifo && n == 0)
            return fifo_read();
        if (size == 4 && reg == kPacketSize)
            return endpoint_[n].packet_size;
        if (size == 4 && reg == kEndpointState)
            return status_of(endpoint_[n]);
        if (size == 4 && reg == kDataSize) {
            if (n)
                return 0;
            return static_cast<std::uint32_t>(from_host_.empty() ? to_host_.size() : from_host_.size());
        }
        throw UnmappedOffset(name(), offset);
    }
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (offset >= kDmaBase && offset < kDmaEnd) {
        const unsigned n = (offset - kDmaBase) >> 8;
        const Dma& d = dma_[n];
        const Addr reg = offset & 0xFF;
        if (reg == kDmaPacket)
            return d.packet_size;
        if (reg == kDmaConfig)
            return d.config;
        if (n) {
            switch (reg) {
            case kDmaBusy: return 0;  // a packet is moved as it comes, so never in the middle of one
            case kDmaControl: return d.control;
            case kDmaPending: return d.pending;
            case kDmaDescriptor: return d.descriptor;
            case kDmaReceived: return d.received;
            default: break;
            }
        }
        throw UnmappedOffset(name(), offset);
    }
    if (offset >= kSetup && offset < kStatus && offset % 4 == 0)
        return setup_[(offset - kSetup) / 4];
    switch (offset) {
    case kDmaSummary: {
        std::uint32_t pending = 0;
        for (unsigned n = 1; n < kEndpoints; n++)
            pending |= std::uint32_t{dma_[n].pending != 0} << n;
        return pending;
    }
    case kDmaEnable: return dma_enable_;
    case kDmaOn: return dma_on_;
    case kEvents: return events_ | status_;
    case kEventsMask: return events_mask_;
    case kBusState: return 0;  // never suspended
    case kAddress: return address_ | speed_;
    case kFrame: return frame_;
    case kTestMode: return test_mode_;
    case kStatus: return status_ | mask_;
    case kEndpointStatus: return endpoint_status_;
    case kEndpointMask: return endpoint_mask_;
    default: break;
    }
    throw UnmappedOffset(name(), offset);
}

void Udc::write(Addr offset, unsigned size, std::uint32_t value) {
    if (offset >= kEndpointBank && offset < kBankEnd) {
        const unsigned n = (offset - kEndpointBank) / 0x10;
        const Addr reg = offset % 0x10;
        if (reg == kFifo && n == 0) {
            fifo_write(size == 1 ? 1 : 2, value);
            return;
        }
        if (size == 4 && reg == kPacketSize) {
            if (value > 0x7FF) {
                stop("a packet size of " + number(value));
                return;
            }
            endpoint_[n].packet_size = value;
            return;
        }
        if (size == 4 && reg == kEndpointState) {
            if (value & ~kConfigBits) {
                stop("unknown bits in the status of endpoint " + number(n) + ": " + number(value));
                return;
            }
            endpoint_[n].config = value;
            changed();
            return;
        }
        throw UnmappedOffset(name(), offset);
    }
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (offset >= kDmaBase && offset < kDmaEnd) {
        const unsigned n = (offset - kDmaBase) >> 8;
        Dma& d = dma_[n];
        const Addr reg = offset & 0xFF;
        if (reg == kDmaPacket) {
            if (!value || value > 0x7FF) {
                stop("a DMA packet size of " + number(value));
                return;
            }
            d.packet_size = value;
            return;
        }
        if (reg == kDmaConfig) {
            if (value != kDmaConfigured) {
                stop("unknown DMA configuration: " + number(value));
                return;
            }
            d.config = value;
            return;
        }
        if (n && reg == kDmaControl) {
            dma_control(n, value);
            return;
        }
        if (n && reg == kDmaPending) {
            if (value & ~kDmaBits) {
                stop("unknown DMA interrupt bits: " + number(value));
                return;
            }
            d.pending &= ~value;
            lines();
            return;
        }
        if (n && reg == kDmaDescriptor) {
            d.descriptor = value;
            return;
        }
        throw UnmappedOffset(name(), offset);
    }
    switch (offset) {
    case kDmaEnable:
        dma_enable_ = value;
        lines();
        return;
    case kDmaOn:
        if (value > 1) {
            stop("unknown value at 0x014: " + number(value));
            return;
        }
        dma_on_ = value;
        lines();
        return;
    case kEvents:  // bits 0 to 7 are those of 0x220
        if (value & ~(0xFF | kBusEvents | kOtherEvents)) {
            stop("unknown events acknowledged: " + number(value));
            return;
        }
        events_ &= ~value;
        status_ &= ~value;
        lines();
        return;
    case kEventsMask:
        if (value & ~kOtherEvents) {
            stop("unknown value at 0x028: " + number(value));
            return;
        }
        events_mask_ = value;
        lines();
        return;
    case kBeforePhy0:
    case kBeforePhy1:
        if (value) {
            stop("not 0 at 0x02C or 0x030: " + number(value));
            return;
        }
        return;
    case kPower:
        if (value != 2 && value != 4) {
            stop("unknown power value: " + number(value));
            return;
        }
        power_ = value;
        return;
    case kAddress:
        if (value & ~0x77Fu) {
            stop("unknown bits of the address and state: " + number(value));
            return;
        }
        address_ = value;
        return;
    case kTestMode:
        if (value) {
            stop("a USB test mode, which is not modelled");
            return;
        }
        return;
    case kCommand: {
        command(value);
        return;
    }
    case kStatus: {  // write 1 to clear; the mask is written whole
        if (value & ~0xFFFFu) {
            stop("unknown interrupt bits: " + number(value));
            return;
        }
        const bool frames = wants_frames();
        status_ &= ~(value & 0xFF);
        mask_ = value & 0xFF00;
        lines();
        if (frames != wants_frames())
            changed();
        return;
    }
    case kEndpointStatus: endpoint_status_ &= ~value; return;
    case kEndpointMask: endpoint_mask_ = value; return;
    default: break;
    }
    throw UnmappedOffset(name(), offset);
}

void Udc::command(std::uint32_t value) {
    const unsigned n = value >> 4;
    const unsigned code = value & 0xF;
    if (value > 0xFF || n >= kEndpoints) {
        stop("unknown command: " + number(value));
        return;
    }
    // Those of endpoint 0 alone.
    if (n && (code == 0x1 || code == 0x9 || code == 0xA || code == 0xB || code == 0xC || code == 0xE)) {
        stop("command " + number(code) + " for endpoint " + number(n));
        return;
    }
    Endpoint& e = endpoint_[n];
    switch (code) {
    case 0x1: setup_done_ = true; break;
    case 0x2: e.toggle = false; break;
    case 0x3:
        e.state = kReady;
        e.toggle = false;
        e.disabled = false;
        break;
    case 0x4: e.state = kStalled; break;
    case 0x5: e.state = kInvalid; break;
    case 0x7: e.disabled = true; break;
    case 0x8: e.disabled = false; break;
    case 0x9:
        for (unsigned i = 1; i < kEndpoints; i++)
            endpoint_[i].state = kInvalid;
        break;
    case 0xA:
        pull_up_ = true;
        if (on_pull_up)
            on_pull_up();
        break;
    case 0xB: break;  // the SETUP registers have been read; they stay until the next one
    case 0xC:         // the end of a packet shorter than the packet size
    case 0xE:         // send an empty one
        if (code == 0xE && !to_host_.empty()) {
            stop("an empty packet asked for while the FIFO holds data");
            return;
        }
        in_ready_ = true;
        break;
    case 0xD:
        if (!n)
            clear_fifo();
        break;
    default: {
        stop("unknown command: " + number(value));
        return;
    }
    }
    changed();
}

// The FIFO is 16 bits wide.
std::uint32_t Udc::fifo_read() {
    if (from_host_.empty()) {
        stop("a read of the empty FIFO");
        return 0;
    }
    const std::size_t count = std::min<std::size_t>(from_host_.size(), 2);
    std::uint32_t value = from_host_[0];
    if (count == 2)
        value |= std::uint32_t{from_host_[1]} << 8;
    from_host_.erase(from_host_.begin(), from_host_.begin() + static_cast<std::ptrdiff_t>(count));
    if (from_host_.empty())
        changed();
    return value;
}

void Udc::fifo_write(unsigned bytes, std::uint32_t value) {
    if (!from_host_.empty() || in_ready_ || to_host_.size() + bytes > endpoint_[0].packet_size) {
        stop("a write to the FIFO, which has no room for it");
        return;
    }
    for (unsigned i = 0; i < bytes; i++)
        to_host_.push_back(static_cast<std::uint8_t>(value >> 8 * i));
    if (to_host_.size() == endpoint_[0].packet_size) {
        in_ready_ = true;
        changed();
    }
}

void Udc::dma_control(unsigned n, std::uint32_t value) {
    Dma& d = dma_[n];
    if (value != 0 && value != kStart && value != kAbort) {
        stop("unknown DMA control: " + number(value));
        return;
    }
    d.control = value;
    if (value != kStart)
        return;
    if (!d.packet_size || d.config != kDmaConfigured) {
        stop("DMA of endpoint " + number(n) + " started without its packet size and configuration");
        return;
    }
    d.at = d.descriptor;
    d.offset = d.received = 0;
    changed();
}

// ---- the other end of the cable

void Udc::begin_bus_reset() {
    if (!pulled_up())
        return;
    bus_ready_ = false;
    address_ = 0x100;  // the default state
    speed_ = 0;
    stage_ = Stage::Idle;
    endpoint_[0].state = kReady;
    for (unsigned n = 1; n < kEndpoints; n++) {
        endpoint_[n].state = kInvalid;
        endpoint_[n].toggle = false;
    }
    clear_fifo();
    event(kBusReset);
}

void Udc::end_bus_reset() {
    if (!pulled_up())
        return;
    bus_ready_ = true;
    speed_ = 0x2000;  // high speed
    event(kBusResetOver);
    changed();
}

bool Udc::wants_frames() const { return pulled_up() && bus_ready_ && !(mask_ >> 8 & kStartOfFrame); }

void Udc::start_of_frame(unsigned frame) {
    if (!wants_frames())
        return;
    frame_ = frame & 0x7FF;
    event(kStartOfFrame);
}

UsbLink::Answer Udc::setup(std::span<const std::uint8_t, 8> packet) {
    if (!pulled_up() || !bus_ready_)
        return Answer::Stall;
    for (unsigned i = 0; i < 4; i++)
        setup_[i] = static_cast<std::uint16_t>(packet[2 * i] | packet[2 * i + 1] << 8);
    const bool to_host = packet[0] & 0x80;
    data_left_ = setup_[3];
    if (!data_left_) {
        stage_ = Stage::StatusIn;
    } else {
        stage_ = to_host ? Stage::DataIn : Stage::DataOut;
    }
    setup_done_ = false;
    endpoint_[0].state = kReady;  // a SETUP ends a stall
    clear_fifo();
    event(kSetupReceived);
    return Answer::Ack;
}

// The status stage waits until the driver says the SETUP is done with, and tells it so.
UsbLink::Answer Udc::status_stage() {
    if (!setup_done_) {
        event(kStatusNak);
        return Answer::Nak;
    }
    stage_ = Stage::Idle;
    to_host_.clear();  // an empty reply the driver may have queued for this stage
    in_ready_ = false;
    event(kStatusDone);
    return Answer::Ack;
}

UsbLink::Answer Udc::in(unsigned endpoint, Bytes& packet) {
    packet.clear();
    if (!pulled_up() || !bus_ready_)
        return Answer::Nak;
    if (endpoint >= kEndpoints)
        return Answer::Stall;
    if (endpoint)
        return move(endpoint, true, &packet, {});
    if (endpoint_[0].state == kStalled)
        return Answer::Stall;
    if (stage_ == Stage::DataIn) {
        if (!in_ready_)
            return Answer::Nak;
        packet = to_host_;
        clear_fifo();
        data_left_ -= std::min(data_left_, packet.size());
        // A short packet, or all that was asked for, ends the data stage.
        if (!data_left_ || packet.size() < endpoint_[0].packet_size)
            stage_ = Stage::StatusOut;
        event(kEndpoint0);
        return Answer::Ack;
    }
    // In a write, or without data, IN is the status stage.
    if (stage_ == Stage::StatusIn || stage_ == Stage::DataOut)
        return status_stage();
    return Answer::Nak;
}

UsbLink::Answer Udc::out(unsigned endpoint, ByteSpan packet) {
    if (!pulled_up() || !bus_ready_)
        return Answer::Nak;
    if (endpoint >= kEndpoints)
        return Answer::Stall;
    if (endpoint)
        return move(endpoint, false, nullptr, packet);
    if (endpoint_[0].state == kStalled)
        return Answer::Stall;
    if (stage_ == Stage::DataOut) {
        if (!from_host_.empty())
            return Answer::Nak;
        if (packet.size() > endpoint_[0].packet_size || packet.size() > data_left_) {
            stop("the host sends more to endpoint 0 than it may");
            return Answer::Stall;
        }
        to_host_.clear();
        in_ready_ = false;
        from_host_.assign(packet.begin(), packet.end());
        data_left_ -= packet.size();
        if (!data_left_ || packet.size() < endpoint_[0].packet_size)
            stage_ = Stage::StatusIn;
        event(kEndpoint0);
        return Answer::Ack;
    }
    // After a read, an empty OUT is the status stage; the host may end the read early.
    if (stage_ == Stage::StatusOut || stage_ == Stage::DataIn) {
        if (!packet.empty())
            return Answer::Stall;
        clear_fifo();
        stage_ = Stage::StatusOut;
        return status_stage();
    }
    return Answer::Nak;
}

// One packet of an endpoint through its DMA. `to_host`: the host asks (IN).
UsbLink::Answer Udc::move(unsigned n, bool to_host, Bytes* in, ByteSpan out) {
    Endpoint& e = endpoint_[n];
    Dma& d = dma_[n];
    if (e.state == kStalled)
        return Answer::Stall;
    if (e.state != kReady || e.disabled || d.control != kStart || ((e.config & kDirectionIn) != 0) != to_host)
        return Answer::Nak;

    std::array<std::uint8_t, 16> raw{};
    if (!bus_.read_block(d.at, raw)) {
        stop("a DMA descriptor outside memory, at " + number(d.at));
        return Answer::Nak;
    }
    const std::uint32_t control = rd32(raw, 0);
    const std::uint32_t buffer = rd32(raw, 4);
    const std::uint32_t size = rd32(raw, 8);
    const std::uint32_t next = rd32(raw, 12);
    const bool known = to_host ? (control == kInLast && next == kLast) ||
                                     (control == kInMore && next != kLast && size % d.packet_size == 0 && size)
                               : (control == kOutBulk || control == kOutOther) && next == kLast;
    if (!known) {
        stop("unknown DMA descriptor of endpoint " + number(n) + ": control " + number(control) + ", size " +
             number(size));
        return Answer::Nak;
    }

    const std::uint32_t left = size - d.offset;
    std::uint32_t length = 0;
    std::uint32_t done = 0;
    if (to_host) {
        length = std::min(left, d.packet_size);
        in->resize(length);
        if (length && !bus_.read_block(buffer + d.offset, *in)) {
            stop("a DMA buffer outside memory, at " + number(buffer));
            return Answer::Nak;
        }
        if (length == left) {
            if (control == kInMore) {
                d.at = next;
                d.offset = 0;
            } else {
                done = kDone;
            }
        } else {
            d.offset += length;
        }
    } else {
        length = static_cast<std::uint32_t>(out.size());
        if (length > left || length > d.packet_size) {
            stop("a packet of " + number(length) + " bytes does not fit what endpoint " + number(n) + " waits for");
            return Answer::Nak;
        }
        if (length && !bus_.write_block(buffer + d.offset, out)) {
            stop("a DMA buffer outside memory, at " + number(buffer));
            return Answer::Nak;
        }
        d.offset += length;
        if (length < d.packet_size) {
            done = kDone | kShort;
        } else if (d.offset == size) {
            done = kDone;
        }
        // A guess, from what the driver does with the bit: an empty packet ended a transfer
        // that had data, and the driver reports that packet to the next request.
        if (done && !length && d.offset) {
            const std::uint32_t marked = control | kEndedByEmpty;
            const std::array<std::uint8_t, 4> word = {
                static_cast<std::uint8_t>(marked), static_cast<std::uint8_t>(marked >> 8),
                static_cast<std::uint8_t>(marked >> 16), static_cast<std::uint8_t>(marked >> 24)};
            bus_.write_block(d.at, word);
        }
    }
    d.received += length;
    e.toggle = !e.toggle;
    if (done) {
        d.control = 0;
        d.pending |= done;
        lines();
    }
    return Answer::Ack;
}

}  // namespace vitaemu
