#include "host/usb/usbip_server.h"

#include <algorithm>
#include <format>
#include <utility>

#include "host/net/packets.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kMicrosecond = 1'000'000;
// How often the sockets are looked at: each frame, or each microframe while a client has the device.
constexpr Picoseconds kIdleLook = 1000 * kMicrosecond;
constexpr Picoseconds kBusyLook = 125 * kMicrosecond;
constexpr std::size_t kBatch = 256 * 1024;
constexpr std::size_t kMostVisitors = 8;
constexpr std::uint32_t kMostData = 64 << 20;  // of one request

// Descriptors
constexpr std::uint8_t kInterface = 4;
constexpr std::uint8_t kEndpoint = 5;

// A host gives a device its address and resets a hub's port. The first is done here, by UsbHost, and a client keeps
// both to itself; one that does not gets the answer that Linux gives.
bool is_the_hosts(const UsbControl::Setup& setup) {
    constexpr std::uint8_t kSetFeature = 3;
    constexpr std::uint8_t kSetAddress = 5;
    return (setup[0] == 0x00 && setup[1] == kSetAddress) || (setup[0] == 0x23 && setup[1] == kSetFeature);
}

usbip::Device describe(const UsbDescriptors& found, UsbLink::Speed speed) {
    const Bytes& d = found.device;
    usbip::Device out{
        .path = "/sys/devices/vitaemu/usb1/1-1",
        .bus_id = "1-1",
        .bus = 1,
        .number = 2,
        .vendor = rd16(d, 8),
        .product = rd16(d, 10),
        .release = rd16(d, 12),
        .kind = d[4],
        .subclass = d[5],
        .protocol = d[6],
        .configurations = d[17],
    };
    switch (speed) {
    case UsbLink::Speed::Low: out.speed = usbip::Device::Speed::Low; break;
    case UsbLink::Speed::Full: out.speed = usbip::Device::Speed::Full; break;
    case UsbLink::Speed::High: out.speed = usbip::Device::Speed::High; break;
    }
    return out;
}

}  // namespace

UsbipServer::UsbipServer(Scheduler& scheduler, UsbLog log, std::shared_ptr<NetListener> listener)
    : scheduler_(scheduler), log_(std::move(log)), listener_(std::move(listener)) {
    arm();
}

UsbipServer::~UsbipServer() { scheduler_.cancel(timer_); }

void UsbipServer::arm() {
    timer_ = scheduler_.schedule(taken_ ? kBusyLook : kIdleLook, [this] {
        look();
        arm();
    });
}

void UsbipServer::attached(UsbLink& link, const UsbDescriptors& device, Port port) {
    link_ = &link;
    port_ = std::move(port);
    device_ = describe(device, link.speed());
    pipes_.assign(1, Pipe{.packet_size = device.device[7]});
    last_ = 0;
    const ByteSpan all = device.configuration;
    for (std::size_t at = 0; at + 2 <= all.size() && all[at] >= 2 && at + all[at] <= all.size(); at += all[at]) {
        const ByteSpan d = all.subspan(at, all[at]);
        if (d[1] == kInterface && d.size() >= 9 && d[3] == 0) {
            device_.interfaces.push_back({.kind = d[5], .subclass = d[6], .protocol = d[7]});
        } else if (d[1] == kEndpoint && d.size() >= 7) {
            pipes_.push_back({.endpoint = d[2] & 0xFu, .in = (d[2] & 0x80) != 0, .packet_size = rd16(d, 4) & 0x7FFu});
        }
    }
    log_(std::format("usb: a console, {:04X}:{:04X}, is there for a USB/IP client: 127.0.0.1, port {}, device {}",
                     device_.vendor, device_.product, listener_->port(), device_.bus_id));
}

void UsbipServer::detached() {
    link_ = nullptr;
    pipes_.clear();
    if (!taken_)
        return;
    drop_client();
    log_("usb: the console has left the bus, and the USB/IP client is told so");
}

void UsbipServer::look() {
    while (std::optional<NetStream> caller = listener_->accept()) {
        if (visitors_.size() == kMostVisitors)
            visitors_.erase(visitors_.begin());
        visitors_.push_back({.stream = std::move(*caller)});
    }
    std::erase_if(visitors_, [this](NetChannel& visitor) { return answer(visitor); });
    if (taken_)
        serve();
}

bool UsbipServer::answer(NetChannel& visitor) {
    visitor.stream.receive(visitor.in, usbip::kOperationSize + usbip::kBusIdSize);
    if (visitor.stream.state() == NetStream::State::Closed)
        return true;
    if (visitor.in.size() < usbip::kOperationSize)
        return false;
    switch (static_cast<usbip::Operation>(net::be16(visitor.in, 2))) {
    case usbip::Operation::ListRequest: {
        const bool there = link_ && !taken_;
        usbip::add_operation(visitor.out, usbip::Operation::ListReply);
        net::add32(visitor.out, there ? 1 : 0);
        if (there)
            usbip::add_device(visitor.out, device_, true);
        visitor.flush();  // it is short, and the buffer of a new connection empty
        return true;
    }
    case usbip::Operation::ImportRequest:
        if (visitor.in.size() < usbip::kOperationSize + usbip::kBusIdSize)
            return false;
        import(visitor);
        return true;
    default: return true;
    }
}

void UsbipServer::import(NetChannel& visitor) {
    const ByteSpan field = ByteSpan(visitor.in).subspan(usbip::kOperationSize, usbip::kBusIdSize);
    const std::string_view text = text_in(field);
    const bool given = link_ && !taken_ && text.substr(0, text.find('\0')) == device_.bus_id;
    usbip::add_operation(visitor.out, usbip::Operation::ImportReply, given);
    if (given)
        usbip::add_device(visitor.out, device_, false);
    visitor.flush();
    if (!given)
        return;
    visitor.in.erase(visitor.in.begin(), visitor.in.begin() + usbip::kOperationSize + usbip::kBusIdSize);
    client_ = std::move(visitor);
    taken_ = true;
    log_("usb: a USB/IP client has the console; from here on two runs are not alike");
}

void UsbipServer::drop_client() {
    client_ = {};
    taken_ = false;
}

void UsbipServer::serve() {
    client_.flush();
    try {
        while (client_.stream.receive(client_.in, kBatch) != 0)
            take_requests(client_.in);
    } catch (const FormatError& e) {
        let_go(std::string("the USB/IP client is sent away: ") + e.what());
        return;
    }
    if (client_.stream.state() == NetStream::State::Closed)
        let_go("the USB/IP client has let go of the console");
}

// The console sees what it sees when a PC is switched off and on: a reset.
void UsbipServer::let_go(const std::string& why) {
    drop_client();
    log_("usb: " + why);
    port_.reset();
}

void UsbipServer::take_requests(Bytes& in) {
    std::size_t at = 0;
    while (in.size() - at >= usbip::kHeaderSize) {
        const ByteSpan rest = ByteSpan(in).subspan(at);
        const ByteSpan header = rest.first(usbip::kHeaderSize);
        std::size_t size = usbip::kHeaderSize;
        switch (usbip::command_of(header)) {
        case usbip::Command::Submit: {
            const usbip::Submit what = usbip::read_submit(header);
            if (what.isochronous)
                throw FormatError("it wants an isochronous transfer, which the console's controller has none of here");
            if (what.length > kMostData)
                throw FormatError("a request with too much data");
            if (!what.in)
                size += what.length;
            if (rest.size() < size) {
                in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(at));
                return;
            }
            submit(what, rest.subspan(usbip::kHeaderSize, size - usbip::kHeaderSize));
            break;
        }
        case usbip::Command::Unlink: unlink(usbip::read_unlink(header)); break;
        default: throw FormatError("what it sent is not a request");
        }
        at += size;
    }
    in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(at));
}

void UsbipServer::submit(const usbip::Submit& what, ByteSpan data) {
    const auto pipe = std::ranges::find_if(
        pipes_, [&](const Pipe& p) { return p.endpoint == what.endpoint && (p.in == what.in || !p.endpoint); });
    if (pipe == pipes_.end() || (!what.endpoint && is_the_hosts(what.setup))) {
        usbip::add_submit_reply(client_.out, what.sequence, usbip::Status::Stall, 0, {});
        client_.flush();
        return;
    }
    pipe->requests.push_back({.what = what, .data = Bytes(data.begin(), data.end())});
    port_.wake();
}

void UsbipServer::unlink(const usbip::Unlink& what) {
    usbip::Status status = usbip::Status::Ok;  // it has had its reply
    for (Pipe& pipe : pipes_) {
        const auto found =
            std::ranges::find(pipe.requests, what.which, [](const Request& r) { return r.what.sequence; });
        if (found == pipe.requests.end())
            continue;
        if (found == pipe.requests.begin())
            pipe.begun = false;
        pipe.requests.erase(found);
        status = usbip::Status::Unlinked;
        break;
    }
    usbip::add_unlink_reply(client_.out, what.sequence, status);
    client_.flush();
}

// The pipes take turns.
UsbDriver::Step UsbipServer::step() {
    for (std::size_t i = 1; i <= pipes_.size(); i++) {
        const std::size_t next = (last_ + i) % pipes_.size();
        if (!pipes_[next].requests.empty() && move(pipes_[next])) {
            last_ = next;
            return Step::Moved;
        }
    }
    return Step::Idle;
}

// These four say whether a packet went over the wire.
bool UsbipServer::move(Pipe& pipe) {
    if (!pipe.endpoint)
        return move_control(pipe);
    return pipe.in ? move_in(pipe) : move_out(pipe);
}

bool UsbipServer::move_control(Pipe& pipe) {
    Request& request = pipe.requests.front();
    if (!std::exchange(pipe.begun, true))
        control_.start(request.what.setup, request.data, pipe.packet_size);
    const UsbControl::Step step = control_.step(*link_);
    if (step == UsbControl::Step::Wait)
        return false;
    moved_ = control_.moved();
    if (step == UsbControl::Step::Failed) {
        finish(pipe, usbip::Status::Stall, 0);
    } else if (step == UsbControl::Step::Done) {
        if (request.what.in) {
            request.data = control_.data();
            received(pipe, usbip::Status::Ok);
        } else {
            finish(pipe, usbip::Status::Ok, request.data.size());
        }
    }
    return true;
}

bool UsbipServer::move_in(Pipe& pipe) {
    packet_.clear();
    switch (link_->in(pipe.endpoint, packet_)) {
    case UsbLink::Answer::Nak: return false;
    case UsbLink::Answer::Stall:
        moved_ = 0;
        received(pipe, usbip::Status::Stall);
        return true;
    case UsbLink::Answer::Ack: break;
    }
    moved_ = packet_.size();
    Request& request = pipe.requests.front();
    net::add(request.data, packet_);
    if (packet_.size() < pipe.packet_size || request.data.size() >= request.what.length)
        received(pipe, usbip::Status::Ok);
    return true;
}

bool UsbipServer::move_out(Pipe& pipe) {
    Request& request = pipe.requests.front();
    const ByteSpan left = ByteSpan(request.data).subspan(request.sent);
    const std::size_t size = std::min<std::size_t>(pipe.packet_size, left.size());
    switch (link_->out(pipe.endpoint, left.first(size))) {
    case UsbLink::Answer::Nak: return false;
    case UsbLink::Answer::Stall:
        moved_ = 0;
        finish(pipe, usbip::Status::Stall, request.sent);
        return true;
    case UsbLink::Answer::Ack: break;
    }
    moved_ = size;
    request.sent += size;
    const bool empty_one_follows = size == pipe.packet_size && (request.what.flags & usbip::Submit::kZeroPacket);
    if (request.sent == request.data.size() && !empty_one_follows)
        finish(pipe, usbip::Status::Ok, request.sent);
    return true;
}

// The front request has all it gets from the device.
void UsbipServer::received(Pipe& pipe, usbip::Status status) {
    const Request& request = pipe.requests.front();
    const ByteSpan data = ByteSpan(request.data).first(std::min<std::size_t>(request.data.size(), request.what.length));
    if (status == usbip::Status::Ok) {
        if (request.data.size() > request.what.length) {
            status = usbip::Status::TooMuch;
        } else if (request.data.size() < request.what.length && (request.what.flags & usbip::Submit::kShortNotOk)) {
            status = usbip::Status::TooLittle;
        }
    }
    finish(pipe, status, data.size(), data);
}

void UsbipServer::finish(Pipe& pipe, usbip::Status status, std::size_t length, ByteSpan data) {
    usbip::add_submit_reply(client_.out, pipe.requests.front().what.sequence, status, length, data);
    pipe.requests.pop_front();
    pipe.begun = false;
    client_.flush();
}

}  // namespace vitaemu
