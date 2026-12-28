#include "host/usb/mtp_pipe.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace vitaemu {

namespace {

// Container types, and the codes used here (USB PTP and MTP).
constexpr std::uint16_t kCommand = 1, kData = 2, kResponse = 3, kEvent = 4;
constexpr std::uint16_t kOk = 0x2001, kGeneralError = 0x2002, kDeviceBusy = 0x2019, kCancelled = 0x201F;
constexpr std::size_t kHeader = 12;
constexpr std::uint32_t kLengthNotSaid = 0xFFFFFFFF;  // data of 4 GB and more
// The class request the console answers for its state (psp2 usbmtp: 0x64 Cancel, 0x66 Device
// Reset, 0x67 Get Device Status). MtpLink has no cancel, so only the last one is sent.
constexpr std::uint8_t kGetDeviceStatus = 0x67;
// [G] how often a console that stays busy after a stall is asked again.
constexpr unsigned kStatusTries = 1000;

void header(Bytes& out, std::uint32_t length, std::uint16_t type, const MtpMessage& m) {
    out.resize(kHeader);
    wr32(out, 0, length);
    wr16(out, 4, type);
    wr16(out, 6, m.code);
    wr32(out, 8, m.transaction);
}

// A response or an event: header and up to five words, the whole of one packet.
bool message(const Bytes& packet, std::uint16_t type, MtpMessage& out) {
    const std::size_t size = packet.size();
    if (size < kHeader || size > kHeader + 20 || (size - kHeader) % 4 || rd32(packet, 0) != size ||
        rd16(packet, 4) != type)
        return false;
    out.code = rd16(packet, 6);
    out.transaction = rd32(packet, 8);
    out.parameters.clear();
    for (std::size_t at = kHeader; at < size; at += 4)
        out.parameters.push_back(rd32(packet, at));
    return true;
}

}  // namespace

void UsbControl::start(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t index,
                       std::uint16_t length, unsigned packet_size) {
    setup_ = {type,
              request,
              static_cast<std::uint8_t>(value),
              static_cast<std::uint8_t>(value >> 8),
              static_cast<std::uint8_t>(index),
              static_cast<std::uint8_t>(index >> 8),
              static_cast<std::uint8_t>(length),
              static_cast<std::uint8_t>(length >> 8)};
    stage_ = Stage::Setup;
    length_ = length;
    packet_size_ = packet_size;
    data_.clear();
}

UsbControl::Step UsbControl::step(UsbLink& device) {
    UsbLink::Answer answer = UsbLink::Answer::Ack;
    packet_.clear();
    switch (stage_) {
    case Stage::Setup: answer = device.setup(setup_); break;
    case Stage::DataIn:
    case Stage::StatusIn: answer = device.in(0, packet_); break;
    case Stage::StatusOut: answer = device.out(0, {}); break;
    }
    if (answer == UsbLink::Answer::Nak)
        return Step::Wait;
    if (answer == UsbLink::Answer::Stall)
        return Step::Failed;
    moved_ = stage_ == Stage::Setup ? setup_.size() : packet_.size();
    switch (stage_) {
    case Stage::Setup: stage_ = length_ ? Stage::DataIn : Stage::StatusIn; break;
    case Stage::DataIn:
        if (packet_.size() > packet_size_ || data_.size() + packet_.size() > length_)
            return Step::Failed;  // more than was asked for
        data_.insert(data_.end(), packet_.begin(), packet_.end());
        if (packet_.size() < packet_size_ || data_.size() == length_)
            stage_ = Stage::StatusOut;
        break;
    case Stage::StatusIn: return packet_.empty() ? Step::Done : Step::Failed;
    case Stage::StatusOut: return Step::Done;
    }
    return Step::Moved;
}

MtpPipe::MtpPipe(UsbLink& device, MtpProgram& program, UsbLog log, const MtpEndpoints& endpoints,
                 std::function<void()> wake)
    : device_(device), program_(program), log_(std::move(log)), ep_(endpoints), wake_(std::move(wake)) {}

void MtpPipe::transact(const MtpMessage& command, const Bytes* data, std::function<void(Result)> done) {
    if (done_)
        throw std::logic_error("MtpPipe: a transaction is under way");
    if (command.parameters.size() > 5 || !done)
        throw std::logic_error("MtpPipe: not a command");
    if (dead_)
        return;  // the program has been told; `done` never comes
    command_ = command;
    done_ = std::move(done);
    header(send_, static_cast<std::uint32_t>(kHeader + 4 * command.parameters.size()), kCommand, command);
    for (const std::uint32_t p : command.parameters) {
        send_.resize(send_.size() + 4);
        wr32(send_, send_.size() - 4, p);
    }
    send_data_.clear();
    if (data) {
        const std::uint64_t length = kHeader + static_cast<std::uint64_t>(data->size());
        send_data_.reserve(static_cast<std::size_t>(length));
        header(send_data_, length < kLengthNotSaid ? static_cast<std::uint32_t>(length) : kLengthNotSaid, kData,
               command);
        send_data_.insert(send_data_.end(), data->begin(), data->end());
    }
    sent_ = 0;
    phase_ = Phase::Command;
    data_.clear();
    had_data_ = cut_short_ = false;
    wake_();
}

void MtpPipe::detach() {
    if (dead_)
        return;
    dead_ = true;
    done_ = nullptr;
    program_.detached();
}

void MtpPipe::fail(const std::string& why) {
    log_("usb: MTP stopped: " + why);
    detach();
}

MtpPipe::Step MtpPipe::step() {
    if (dead_)
        return Step::Idle;
    if (const Step s = events(); s != Step::Idle || dead_)
        return s;
    if (recovery_ != Recovery::None)
        return recover();
    if (!done_)
        return Step::Idle;
    if (phase_ == Phase::Command || phase_ == Phase::DataOut)
        return send();
    return receive();
}

// An event is one packet on the interrupt endpoint.
MtpPipe::Step MtpPipe::events() {
    if (events_stalled_)
        return Step::Idle;
    packet_.clear();
    const UsbLink::Answer answer = device_.in(ep_.interrupt, packet_);
    if (answer == UsbLink::Answer::Nak)
        return Step::Idle;
    if (answer == UsbLink::Answer::Stall) {
        // The console's driver never halts this one on purpose.
        events_stalled_ = true;
        log_("usb: the event endpoint is halted; no more events");
        moved_ = 0;
        return Step::Moved;
    }
    moved_ = packet_.size();
    MtpMessage event;
    if (!message(packet_, kEvent, event)) {
        fail("a malformed event");
    } else {
        program_.event(event);
    }
    return Step::Moved;
}

MtpPipe::Step MtpPipe::send() {
    const std::size_t size = moved_ = std::min<std::size_t>(ep_.out_size, send_.size() - sent_);
    switch (device_.out(ep_.out, ByteSpan(send_).subspan(sent_, size))) {
    case UsbLink::Answer::Nak:
        // The console may answer without taking all of it, so look at what it says.
        return receive();
    case UsbLink::Answer::Stall: stalled(ep_.out); return Step::Moved;
    case UsbLink::Answer::Ack: break;
    }
    sent_ += size;
    // A short or empty packet ends the container.
    if (size == ep_.out_size)
        return Step::Moved;
    sent_ = 0;
    if (phase_ == Phase::Command && !send_data_.empty()) {
        send_ = std::move(send_data_);
        send_data_.clear();
        phase_ = Phase::DataOut;
    } else {
        send_.clear();
        phase_ = Phase::Answer;
    }
    return Step::Moved;
}

MtpPipe::Step MtpPipe::receive() {
    packet_.clear();
    switch (device_.in(ep_.in, packet_)) {
    case UsbLink::Answer::Nak: return Step::Idle;
    case UsbLink::Answer::Stall: stalled(0x80 | ep_.in); return Step::Moved;
    case UsbLink::Answer::Ack: break;
    }
    moved_ = packet_.size();
    if (packet_.size() > ep_.in_size) {
        fail("a packet longer than the endpoint's");
    } else {
        took(packet_);
    }
    return Step::Moved;
}

void MtpPipe::took(const Bytes& packet) {
    const bool full = packet.size() == ep_.in_size;
    if (phase_ == Phase::DataZlp) {
        if (!packet.empty()) {
            fail("no empty packet after data that ends on a full one");
            return;
        }
        phase_ = Phase::Answer;
        return;
    }
    if (phase_ == Phase::DataIn) {
        data_.insert(data_.end(), packet.begin(), packet.end());
    } else {
        // The console sends an empty packet to end a transfer it gave up (psp2 usbmtp).
        if (packet.empty())
            return;
        if (packet.size() < kHeader) {
            fail("a container shorter than its header");
            return;
        }
        if (rd16(packet, 4) != kData) {
            MtpMessage response;
            if (!message(packet, kResponse, response)) {
                fail("a malformed response");
                return;
            }
            if (response.transaction != command_.transaction) {
                // The console sends the answer to a transfer it gave up late, with the next one.
                log_("usb: a late response to transaction " + std::to_string(response.transaction) + " dropped");
                return;
            }
            if (phase_ != Phase::Answer)
                log_("usb: the console answered before taking all that was sent");
            if (cut_short_ && response.code == kOk) {
                fail("data cut short, and then \"OK\"");
                return;
            }
            finish(std::move(response));
            return;
        }
        const std::uint32_t length = rd32(packet, 0);
        if (phase_ != Phase::Answer || had_data_ || length < kHeader || rd16(packet, 6) != command_.code ||
            rd32(packet, 8) != command_.transaction) {
            fail("a data container that does not belong here");
            return;
        }
        data_length_ = length == kLengthNotSaid ? 0 : length;
        had_data_ = true;
        phase_ = Phase::DataIn;
        // Reserve what is said, within reason: a wrong length must not ask for gigabytes.
        if (data_length_)
            data_.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(data_length_, 256u << 20) - kHeader));
        data_.assign(packet.begin() + kHeader, packet.end());
        // A header in a transfer of its own: the data follows.
        if (packet.size() == kHeader && data_length_ != kHeader)
            return;
    }
    const std::uint64_t got = kHeader + data_.size();
    if (data_length_ && got > data_length_) {
        fail("more data than the container says");
        return;
    }
    if (!full) {
        cut_short_ = data_length_ && got < data_length_;
        phase_ = Phase::Answer;
    } else if (data_length_ && got == data_length_) {
        phase_ = Phase::DataZlp;
    }
}

void MtpPipe::finish(MtpMessage response) {
    Result result{std::move(response), std::move(data_)};
    data_.clear();
    send_.clear();
    send_data_.clear();
    // Cleared first: `done` may begin the next one.
    const auto done = std::move(done_);
    done_ = nullptr;
    done(std::move(result));
}

// A halted bulk pipe is how the console gives a transaction up. The host then asks for the
// device's status, clears the halts it names, and asks until it is no longer busy.
void MtpPipe::stalled(unsigned address) {
    stalled_address_ = address;
    status_tries_ = 0;
    recovery_ = Recovery::Status;
    control_.start(0xA1, kGetDeviceStatus, 0, ep_.interface_number, 32);
    log_("usb: the console halted a bulk endpoint");
}

MtpPipe::Step MtpPipe::recover() {
    const UsbControl::Step step = control_.step(device_);
    moved_ = control_.moved();
    switch (step) {
    case UsbControl::Step::Wait: return Step::Idle;
    case UsbControl::Step::Moved: return Step::Moved;
    case UsbControl::Step::Failed: fail("the console refused to recover from a halt"); return Step::Moved;
    case UsbControl::Step::Done: break;
    }
    if (recovery_ == Recovery::Status) {
        const Bytes& d = control_.data();
        if (d.size() < 4) {
            fail("a short device status");
            return Step::Moved;
        }
        status_ = rd16(d, 2);
        to_clear_.clear();
        if (stalled_address_)
            to_clear_.push_back(stalled_address_);
        for (std::size_t at = 4; at + 4 <= d.size(); at += 4) {
            // [G] the console's driver puts endpoint numbers here; either form is read.
            const unsigned number = rd32(d, at) & 0xF;
            const unsigned halted = number == ep_.in ? 0x80 | number : number;
            if ((number == ep_.in || number == ep_.out) && halted != stalled_address_)
                to_clear_.push_back(halted);
        }
        stalled_address_ = 0;
    } else {
        to_clear_.erase(to_clear_.begin());
    }
    if (!to_clear_.empty()) {
        recovery_ = Recovery::Clear;
        control_.start(0x02, 1 /* CLEAR_FEATURE */, 0 /* ENDPOINT_HALT */,
                       static_cast<std::uint16_t>(to_clear_.front()), 0);
        return Step::Moved;
    }
    if (status_ == kDeviceBusy) {
        if (++status_tries_ == kStatusTries) {
            fail("the console stays busy after a halt");
            return Step::Moved;
        }
        recovery_ = Recovery::Status;
        control_.start(0xA1, kGetDeviceStatus, 0, ep_.interface_number, 32);
        return Step::Later;
    }
    recovery_ = Recovery::None;
    if (done_) {
        // [G] no response is waited for: the console's driver mostly sends none after a halt.
        // The code is the status it gave.
        MtpMessage response;
        if (status_ != kOk) {
            response.code = status_;
        } else {
            response.code = cut_short_ ? kCancelled : kGeneralError;
        }
        response.transaction = command_.transaction;
        data_.clear();
        finish(std::move(response));
    }
    return Step::Moved;
}

}  // namespace vitaemu
