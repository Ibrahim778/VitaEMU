#include "host/usb/usb_host.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {

constexpr Picoseconds kMicrosecond = 1'000'000;
constexpr Picoseconds kMillisecond = 1000 * kMicrosecond;
// [G] all of these. A host debounces a new connection for 100 ms and holds reset for 10 ms or
// more (USB 2.0); 10 us is about one 512-byte packet at high speed with its handshake.
constexpr Picoseconds kDebounce = 100 * kMillisecond;
constexpr Picoseconds kReset = 10 * kMillisecond;
constexpr Picoseconds kRecovery = 10 * kMillisecond;
constexpr Picoseconds kAddressRecovery = 2 * kMillisecond;
constexpr Picoseconds kPacket = 10 * kMicrosecond;
constexpr Picoseconds kBusyRetry = kMillisecond;
constexpr Picoseconds kMicroframe = 125 * kMicrosecond;
// USB 2.0, 5.8.4: a microframe holds 7500 bytes, and a bulk packet takes 55 of them besides its data.
constexpr unsigned kMicroframeBytes = 7500, kPacketBytes = 55;

constexpr std::uint16_t kSony = 0x054C, kConsole = 0x04E4;  // psp2 usbmtp
constexpr std::uint8_t kGetDescriptor = 6, kSetAddress = 5, kSetConfiguration = 9;
constexpr std::uint16_t kDeviceDescriptor = 1 << 8, kConfigDescriptor = 2 << 8;

// The first interface with a bulk IN, a bulk OUT and an interrupt IN endpoint.
bool find_mtp(const Bytes& config, MtpEndpoints& out) {
    MtpEndpoints found;
    bool usable = false;
    for (std::size_t at = 0; at + 2 <= config.size();) {
        const std::size_t length = config[at];
        const std::uint8_t type = config[at + 1];
        if (length < 2 || length > config.size() - at)
            return false;
        if (type == 4 && length >= 9) {    // interface
            usable = config[at + 3] == 0;  // alternate setting 0
            found = {};
            found.interface_number = config[at + 2];
        } else if (type == 5 && length >= 7 && usable) {  // endpoint
            const unsigned address = config[at + 2];
            const unsigned number = address & 0xF;
            const unsigned kind = config[at + 3] & 3;
            const unsigned size = rd16(config, at + 4) & 0x7FF;
            if (number && size && kind == 2 && (address & 0x80)) {
                found.in = number;
                found.in_size = size;
            } else if (number && size && kind == 2) {
                found.out = number;
                found.out_size = size;
            } else if (number && kind == 3 && (address & 0x80)) {
                found.interrupt = number;
            }
            if (found.in && found.out && found.interrupt) {
                out = found;
                return true;
            }
        }
        at += length;
    }
    return false;
}

std::string ids(std::uint16_t vendor, std::uint16_t product) {
    char text[16];
    std::snprintf(text, sizeof text, "%04X:%04X", vendor, product);
    return text;
}

}  // namespace

UsbHost::UsbHost(UsbLink& device, Scheduler& scheduler, MtpProgram& program, UsbLog log, Turn turn)
    : device_(device), scheduler_(scheduler), program_(program), log_(std::move(log)), turn_(std::move(turn)) {
    device_.on_change = [this] { changed(); };
    if (device_.pulled_up())
        changed();
}

UsbHost::~UsbHost() {
    device_.on_change = nullptr;
    unplug();
    if (wake_)
        scheduler_.cancel(wake_);
}

// Called from inside the device: only schedules.
void UsbHost::changed() { wake(packet(0)); }

Picoseconds UsbHost::packet(std::size_t bytes) const {
    return by_bytes_ ? (kPacketBytes + bytes) * kMicroframe / kMicroframeBytes : kPacket;
}

void UsbHost::wake(Picoseconds delay) {
    if (wake_)
        return;
    const Picoseconds clock = scheduler_.now();
    const Picoseconds now = turn_.now ? std::max(turn_.now(), clock) : clock;
    wake_ = scheduler_.schedule(now - clock + delay, [this] {
        wake_ = 0;
        service();
    });
    if (turn_.on_alarm_set)
        turn_.on_alarm_set();
}

void UsbHost::after(Picoseconds delay, void (UsbHost::*next)()) {
    timer_ = scheduler_.schedule(delay, [this, next] {
        timer_ = 0;
        // The pull-up may have gone since the last look.
        if (device_.pulled_up()) {
            (this->*next)();
        } else {
            unplug();
        }
    });
}

void UsbHost::unplug() {
    if (timer_)
        scheduler_.cancel(timer_);
    if (frame_)
        scheduler_.cancel(frame_);
    timer_ = frame_ = 0;
    state_ = State::Out;
    if (pipe_) {
        pipe_->detach();
        pipe_.reset();
    }
}

// One look at the device, and at most one packet.
void UsbHost::service() {
    if (!device_.pulled_up()) {
        if (state_ != State::Out)
            unplug();
        return;
    }
    if (state_ == State::Out) {
        state_ = State::Debounce;
        after(kDebounce, &UsbHost::reset_bus);
        return;
    }
    frames();
    if (timer_)
        return;  // waiting for a moment, not for the device
    if (state_ == State::Configured) {
        switch (pipe_->step()) {
        case MtpPipe::Step::Idle: break;
        case MtpPipe::Step::Moved: wake(packet(pipe_->moved())); break;
        case MtpPipe::Step::Later: after(kBusyRetry, &UsbHost::service); break;
        }
    } else if (state_ >= State::DeviceStart && state_ < State::Configured) {
        switch (control_.step(device_)) {
        case UsbControl::Step::Wait: break;
        case UsbControl::Step::Moved: wake(packet(control_.moved())); break;
        case UsbControl::Step::Done: answered(); break;
        case UsbControl::Step::Failed: refuse("it stalled or garbled a request while being set up"); break;
        }
    }
}

void UsbHost::reset_bus() {
    state_ = State::Reset;
    device_.begin_bus_reset();
    after(kReset, &UsbHost::release_bus);
}

void UsbHost::release_bus() {
    state_ = State::Recovery;
    device_.end_bus_reset();
    frames();
    after(kRecovery, &UsbHost::start_enumeration);
}

void UsbHost::start_enumeration() {
    packet_size_ = 64;  // what high speed requires
    request(State::DeviceStart, 0x80, kGetDescriptor, kDeviceDescriptor, 8);
}

void UsbHost::request(State state, std::uint8_t type, std::uint8_t code, std::uint16_t value, std::uint16_t length) {
    state_ = state;
    control_.start(type, code, value, 0, length, packet_size_);
    wake(packet(0));
}

void UsbHost::answered() {
    const Bytes& data = control_.data();
    switch (state_) {
    case State::DeviceStart:
        if (data.size() != 8 || data[1] != 1 || !data[7]) {
            refuse("no device descriptor");
            return;
        }
        packet_size_ = data[7];
        request(State::SetAddress, 0x00, kSetAddress, 1, 0);
        return;
    case State::SetAddress:
        // The device may take a moment to answer at its new address.
        state_ = State::Device;
        control_.start(0x80, kGetDescriptor, kDeviceDescriptor, 0, 18, packet_size_);
        after(kAddressRecovery, &UsbHost::service);
        return;
    case State::Device:
        if (data.size() != 18 || data[1] != 1) {
            refuse("no device descriptor");
            return;
        }
        vendor_ = rd16(data, 8);
        product_ = rd16(data, 10);
        request(State::ConfigStart, 0x80, kGetDescriptor, kConfigDescriptor, 9);
        return;
    case State::ConfigStart:
        if (data.size() != 9 || data[1] != 2 || rd16(data, 2) < 9) {
            refuse("no configuration descriptor");
            return;
        }
        config_length_ = rd16(data, 2);
        request(State::Config, 0x80, kGetDescriptor, kConfigDescriptor, config_length_);
        return;
    case State::Config:
        if (data.size() != config_length_) {
            refuse("a short configuration descriptor");
            return;
        }
        if (vendor_ != kSony || product_ != kConsole) {
            refuse(ids(vendor_, product_) + " is not a console");
            return;
        }
        if (!find_mtp(data, endpoints_)) {
            refuse("no interface with the MTP endpoints");
            return;
        }
        configuration_ = data[5];
        request(State::SetConfiguration, 0x00, kSetConfiguration, configuration_, 0);
        return;
    case State::SetConfiguration:
        state_ = State::Configured;
        log_("usb: a console at high speed, " + ids(vendor_, product_) + ", configured");
        pipe_ = std::make_unique<MtpPipe>(device_, program_, log_, endpoints_, [this] { wake(packet(0)); });
        // The interrupt endpoint is listened to from now on.
        wake(packet(0));
        program_.attached(*pipe_);
        return;
    default: return;
    }
}

void UsbHost::refuse(const std::string& why) {
    state_ = State::Refused;
    log_("usb: the device is left alone: " + why);
}

// Start of frame, eight a frame at high speed, while the device listens.
void UsbHost::frames() {
    if (frame_ || state_ < State::Recovery || state_ == State::Refused || !device_.wants_frames())
        return;
    frame_ = scheduler_.schedule(kMicroframe - scheduler_.now() % kMicroframe, [this] {
        frame_ = 0;
        if (!device_.pulled_up() || !device_.wants_frames())
            return;  // on_change brings them back
        device_.start_of_frame(static_cast<unsigned>(scheduler_.now() / kMillisecond % 2048));
        frames();
    });
}

}  // namespace vitaemu
