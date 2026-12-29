#include "host/usb/usbip_device.h"

#include <algorithm>
#include <format>
#include <utility>

#include "host/net/packets.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kMicrosecond = 1'000'000;
// How often the socket is looked at: each microframe, or each frame while there is no device.
constexpr Picoseconds kBusyLook = 125 * kMicrosecond;
constexpr Picoseconds kIdleLook = 1000 * kMicrosecond;
constexpr std::size_t kBatch = 256 * 1024;

constexpr std::uint8_t kClearFeature = 1, kSetAddress = 5, kSetConfiguration = 9, kSetInterface = 11;

}  // namespace

UsbipDevice::UsbipDevice(Scheduler& scheduler, UsbLog log, Source source)
    : scheduler_(scheduler), log_(std::move(log)), source_(std::move(source)) {
    arm();
}

UsbipDevice::~UsbipDevice() { scheduler_.cancel(timer_); }

UsbLink::Speed UsbipDevice::speed() const {
    switch (device_.speed) {
    case usbip::Device::Speed::Low: return Speed::Low;
    case usbip::Device::Speed::Full: return Speed::Full;
    case usbip::Device::Speed::High: break;
    }
    return Speed::High;
}

void UsbipDevice::arm() {
    timer_ = scheduler_.schedule(stage_ == Stage::There ? kBusyLook : kIdleLook, [this] {
        look();
        arm();
    });
}

void UsbipDevice::look() {
    channel_.flush();
    switch (stage_) {
    case Stage::Away:
        if (Clock::now() >= deadline_)
            connect();
        return;
    case Stage::Connecting:
        if (channel_.stream.state() == NetStream::State::Connecting)
            return;
        if (channel_.stream.state() == NetStream::State::Closed) {
            leave(std::format("no USB/IP server answers on 127.0.0.1, port {}", source_.port));
            return;
        }
        usbip::add_import_request(channel_.out, source_.bus_id);
        channel_.flush();
        stage_ = Stage::Asked;
        return;
    case Stage::Asked: read_import(); return;
    case Stage::There: break;
    }
    try {
        while (channel_.stream.receive(channel_.in, kBatch) != 0) {
            while (read_reply()) {
            }
        }
    } catch (const FormatError& e) {
        leave(e.what());
        return;
    }
    if (channel_.stream.state() == NetStream::State::Closed)
        leave("it was unplugged, or its server let go of it");
}

void UsbipDevice::connect() {
    channel_ = {.stream = NetStream::connect_loopback(source_.port)};
    stage_ = Stage::Connecting;
}

// The console sees it unplugged, if it was there. It is asked for again after a while.
void UsbipDevice::leave(const std::string& why) {
    if (std::exchange(told_, why) != why)
        log_(std::format("usb: the PC's device {} is not there: {}", source_.bus_id, why));
    channel_ = {};
    requests_.clear();
    control_ = {};
    in_ = {};
    out_ = {};
    deadline_ = Clock::now() + source_.retry;
    if (std::exchange(stage_, Stage::Away) == Stage::There && on_change)
        on_change();
}

void UsbipDevice::read_import() {
    constexpr std::size_t kWhole = usbip::kOperationSize + usbip::kDeviceSize;
    Bytes& in = channel_.in;
    channel_.stream.receive(in, kWhole - in.size());
    if (in.size() >= usbip::kOperationSize && !usbip::is_ok(in)) {
        leave("the server has none of that name to give");
        return;
    }
    if (in.size() < kWhole) {
        if (channel_.stream.state() == NetStream::State::Closed)
            leave("the server closed the connection");
        return;
    }
    device_ = usbip::read_device(ByteSpan(in).subspan(usbip::kOperationSize));
    in.clear();
    if (device_.speed > usbip::Device::Speed::High) {
        leave(
            "it runs at a speed of USB 3, which the console has not: a USB 2 socket or hub at the PC makes it slower");
        return;
    }
    told_.clear();
    log_(std::format("usb: the PC's device {}, {:04X}:{:04X}, is in the console's port; two runs with it are not alike",
                     source_.bus_id, device_.vendor, device_.product));
    stage_ = Stage::There;
    if (on_change)
        on_change();
}

bool UsbipDevice::read_reply() {
    Bytes& in = channel_.in;
    if (in.size() < usbip::kHeaderSize)
        return false;
    const usbip::Command command = usbip::command_of(in);
    const usbip::Reply reply = usbip::read_reply(in);
    const auto request = requests_.find(reply.sequence);
    if ((command != usbip::Command::SubmitReply && command != usbip::Command::UnlinkReply) ||
        request == requests_.end())
        throw FormatError("what its server sent is not a reply to a request");
    std::size_t size = usbip::kHeaderSize;
    if (command == usbip::Command::UnlinkReply) {
        requests_.erase(request->second.which);
    } else {
        if (reply.length > request->second.length)
            throw FormatError("its server sent more than it was asked for");
        if (request->second.in)
            size += reply.length;
        if (in.size() < size)
            return false;
        answered(reply, ByteSpan(in).subspan(usbip::kHeaderSize, size - usbip::kHeaderSize));
    }
    requests_.erase(request);
    in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(size));
    return true;
}

// Nobody waits for the reply to a request that was taken back.
void UsbipDevice::answered(const usbip::Reply& reply, ByteSpan data) {
    const auto waits = [&](const Pipe& p) { return p.state == Pipe::State::Asked && p.sequence == reply.sequence; };
    Pipe* pipe = waits(control_) ? &control_ : nullptr;
    for (std::array<Pipe, 16>* const pipes : {&in_, &out_}) {
        const auto found = std::ranges::find_if(*pipes, waits);
        if (found != pipes->end())
            pipe = &*found;
    }
    if (!pipe)
        return;
    pipe->state = Pipe::State::Answered;
    pipe->status = reply.status;
    pipe->data.assign(data.begin(), data.end());
    pipe->given = 0;
    if (on_change)
        on_change();
}

// Asks the server for a transfer. An OUT one has gathered its data.
void UsbipDevice::submit(Pipe& pipe, unsigned endpoint, bool in, std::size_t length, const UsbControl::Setup& setup) {
    pipe.state = Pipe::State::Asked;
    pipe.sequence = ++sequence_;
    pipe.wanted = length;
    const usbip::Submit what{
        .sequence = pipe.sequence,
        .in = in,
        .endpoint = endpoint,
        .flags = in ? usbip::Submit::kIn : 0,
        .length = static_cast<std::uint32_t>(length),
        .interval = speed() == Speed::High ? 8u : 1u,  // Linux wants one: a millisecond
        .setup = setup,
    };
    requests_[pipe.sequence] = {.in = in, .length = what.length};
    usbip::add_submit(channel_.out, what, device_, pipe.data);
    channel_.flush();
}

void UsbipDevice::take_back(Pipe& pipe) {
    if (pipe.state == Pipe::State::Asked) {
        const usbip::Unlink what{.sequence = ++sequence_, .which = pipe.sequence};
        requests_[what.sequence] = {.which = what.which};
        usbip::add_unlink(channel_.out, what, device_);
        channel_.flush();
    }
    pipe = {};
}

void UsbipDevice::take_all_back() {
    std::ranges::for_each(in_, [this](Pipe& p) { take_back(p); });
    std::ranges::for_each(out_, [this](Pipe& p) { take_back(p); });
}

void UsbipDevice::begin_bus_reset() {
    take_back(control_);
    take_all_back();
}

// A configuration or an interface that is set empties its endpoints, and the end of a halt its own.
void UsbipDevice::set_up_anew(const UsbControl::Setup& setup) {
    if ((setup[0] == 0x00 && setup[1] == kSetConfiguration) || (setup[0] == 0x01 && setup[1] == kSetInterface)) {
        take_all_back();
    } else if (setup[0] == 0x02 && setup[1] == kClearFeature) {
        take_back((setup[4] & 0x80 ? in_ : out_)[setup[4] & 0xF]);
    }
}

UsbLink::Answer UsbipDevice::setup(std::span<const std::uint8_t, 8> packet) {
    take_back(control_);
    std::ranges::copy(packet, setup_.begin());
    const std::uint16_t length = rd16(setup_, 6);
    if (setup_[0] == 0x00 && setup_[1] == kSetAddress) {
        control_.state = Pipe::State::Answered;  // the PC has given it one
        return Answer::Ack;
    }
    set_up_anew(setup_);
    const bool in = (setup_[0] & 0x80) != 0;
    if (in || !length)
        submit(control_, 0, in, length, setup_);
    return Answer::Ack;
}

UsbLink::Answer UsbipDevice::in(unsigned endpoint, Bytes& packet) {
    packet.clear();
    if (!endpoint) {
        const bool data_stage = setup_[0] & 0x80 && rd16(setup_, 6);
        return data_stage ? give(control_, packet) : outcome(control_);
    }
    Pipe& pipe = in_[endpoint];
    if (pipe.state == Pipe::State::Idle)
        submit(pipe, endpoint, true, next_.left);
    return give(pipe, packet);
}

UsbLink::Answer UsbipDevice::out(unsigned endpoint, ByteSpan packet) {
    if (!endpoint && setup_[0] & 0x80) {  // the status stage of a read, which may come early
        take_back(control_);
        return Answer::Ack;
    }
    Pipe& pipe = endpoint ? out_[endpoint] : control_;
    if (pipe.state != Pipe::State::Idle)
        return outcome(pipe);
    net::add(pipe.data, packet);
    if (!endpoint) {
        const std::size_t length = rd16(setup_, 6);
        if (pipe.data.size() >= length)
            submit(pipe, 0, false, pipe.data.size(), setup_);
        return Answer::Ack;  // the status stage tells how it went
    }
    if (packet.size() == next_.largest && packet.size() < next_.left)
        return Answer::Ack;  // more of the transfer follows; its last packet waits for the server
    submit(pipe, endpoint, false, pipe.data.size());
    return Answer::Nak;
}

// The next packet of what has come. One that is not full ends the transfer, as does the last byte asked for.
UsbLink::Answer UsbipDevice::give(Pipe& pipe, Bytes& packet) const {
    if (pipe.state != Pipe::State::Answered)
        return Answer::Nak;
    const ByteSpan left = ByteSpan(pipe.data).subspan(pipe.given);
    if (left.empty() && pipe.status != usbip::Status::Ok)
        return outcome(pipe);
    const ByteSpan now = left.first(std::min(left.size(), next_.largest));
    packet.assign(now.begin(), now.end());
    pipe.given += now.size();
    const bool is_short = now.size() < next_.largest && pipe.status == usbip::Status::Ok;
    if (is_short || pipe.given >= pipe.wanted)
        pipe = {};
    return Answer::Ack;
}

// How a transfer without data for the console went. UsbLink knows one way to fail.
UsbLink::Answer UsbipDevice::outcome(Pipe& pipe) {
    if (pipe.state != Pipe::State::Answered)
        return Answer::Nak;
    const usbip::Status status = std::exchange(pipe, {}).status;
    return status == usbip::Status::Ok ? Answer::Ack : Answer::Stall;
}

}  // namespace vitaemu
