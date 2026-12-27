#include "hw/usb/usb_hub.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace vitaemu {

namespace {

constexpr Picoseconds kReset = 10'000'000'000;  // USB 1.1, 11.6.1.5: 10 to 20 ms

// wPortStatus; the changes of its first five bits are 16 bits higher.
constexpr std::uint32_t kConnected = 1, kEnabled = 2, kInReset = 0x10, kPowered = 0x100, kLowSpeed = 0x200;
constexpr unsigned kChange = 16;
constexpr std::uint32_t kChanges = 0x1Fu << kChange;
// Features of a port.
constexpr unsigned kPortEnable = 1, kPortReset = 4, kPortPower = 8, kFirstChange = 16, kLastChange = 20;
constexpr std::size_t kControlPacket = 64;

// 1209:0001 is given out for tests that belong to no maker (pid.codes).
const Bytes kDevice = {18, 1, 0x10, 0x01, 9, 0, 0, kControlPacket, 0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 0, 0, 0, 1};
const Bytes kConfiguration = {9, 2, 25,   0, 1, 1, 0,  0xC0, 0,  // with its own power supply
                              9, 4, 0,    0, 1, 9, 0,  0,    0,  // a hub's interface
                              7, 5, 0x81, 3, 1, 0, 255};         // interrupt IN: which ports have changed
// Each port has its own power switch and over-current protection; power is good after 100 ms.
const Bytes kHub = {9, 0x29, UsbHub::kPorts, 0x09, 0x00, 50, 100, 0x00, 0xFF};

}  // namespace

UsbHub::~UsbHub() {
    for (Port& port : ports_) {
        scheduler_.cancel(port.reset);
        if (port.node.link)
            port.node.link->on_change = nullptr;
    }
}

void UsbHub::plug(unsigned number, UsbLink* device) {
    Port& port = ports_.at(number - 1);
    if (port.node.link == device)
        return;
    if (port.node.link) {
        port.node.link->on_change = nullptr;
        port.node.link = nullptr;
        look(port);
    }
    port.node.link = device;
    if (device)
        device->on_change = [this, &port] { look(port); };
    look(port);
}

void UsbHub::changed(Port& port, std::uint32_t bits) {
    port.status |= bits << kChange;
    if (on_change)
        on_change();
}

void UsbHub::look(Port& port) {
    const bool there = port.status & kPowered && port.node.link && port.node.link->pulled_up();
    if (there == bool(port.status & kConnected))
        return;
    if (port.reset) {
        scheduler_.cancel(port.reset);
        port.reset = 0;
        if (port.node.link)
            port.node.link->end_bus_reset();
    }
    port.status &= ~(kConnected | kEnabled | kInReset | kLowSpeed);
    if (there)
        port.status |= kConnected | (port.node.link->speed() == Speed::Low ? kLowSpeed : 0);
    if (port.status & kPowered)  // a port without power tells of nothing
        changed(port, kConnected);
}

void UsbHub::begin_reset(Port& port) {
    if (!(port.status & kConnected) || port.reset)
        return;
    port.status = (port.status & ~kEnabled) | kInReset;
    port.node.reset();
    port.node.link->begin_bus_reset();
    port.reset = scheduler_.schedule(kReset, [this, &port] { reset_ends(port); });
}

void UsbHub::reset_ends(Port& port) {
    port.reset = 0;
    if (port.node.link->speed() == Speed::High && !port.node.link->fall_back()) {
        diag_.stop("usb", "hub: a device that knows only high speed is behind it");
        return;
    }
    port.node.link->end_bus_reset();
    port.status = (port.status & ~kInReset) | kEnabled;
    changed(port, kInReset);
}

// A reset of the hub takes the power from its ports.
void UsbHub::begin_bus_reset() {
    configuration_ = 0;
    stage_ = Stage::None;
    for (Port& port : ports_) {
        port.status &= ~kPowered;
        look(port);
        port.status = 0;
    }
}

bool UsbHub::wants_frames() const {
    return std::ranges::any_of(ports_,
                               [](const Port& p) { return p.status & kEnabled && p.node.link->wants_frames(); });
}

void UsbHub::start_of_frame(unsigned number) {
    for (Port& port : ports_) {
        if (port.status & kEnabled && port.node.link->wants_frames())
            port.node.link->start_of_frame(number);
    }
}

UsbNode* UsbHub::behind(unsigned address) {
    for (Port& port : ports_) {
        if (port.status & kEnabled) {
            if (UsbNode* const found = port.node.find(address))
                return found;
        }
    }
    return nullptr;
}

UsbHub::Port* UsbHub::port_of(unsigned index) { return index >= 1 && index <= kPorts ? &ports_[index - 1] : nullptr; }

UsbLink::Answer UsbHub::refuse(const std::string& why) {
    diag_.stop("usb", "hub: " + why);
    stage_ = Stage::None;
    return Answer::Stall;
}

bool UsbHub::feature(unsigned request, unsigned what, unsigned index) {
    Port* const port = port_of(index);
    if (!port)
        return false;
    const bool set = request == 3;
    if (!set && what >= kFirstChange && what <= kLastChange) {
        port->status &= ~(1u << what);
    } else if (what == kPortPower) {
        port->status = set ? port->status | kPowered : port->status & ~kPowered;
        look(*port);
        if (!set)
            port->status = 0;
    } else if (set && what == kPortReset) {
        begin_reset(*port);
    } else if (!set && what == kPortEnable) {
        port->status &= ~kEnabled;
    } else {
        return false;
    }
    return true;
}

UsbLink::Answer UsbHub::setup(std::span<const std::uint8_t, 8> p) {
    const unsigned type = p[0];
    const unsigned request = p[1];
    const unsigned value = p[2] | p[3] << 8;
    const unsigned index = p[4] | p[5] << 8;
    const unsigned length = p[6] | p[7] << 8;
    const auto reply = [&](Bytes data) {
        data.resize(std::min<std::size_t>(data.size(), length));
        reply_ = std::move(data);  // each fits one packet
        stage_ = Stage::Reply;
        return Answer::Ack;
    };
    bool done = false;
    if (type == 0x80 && request == 6) {
        if (value == 0x100)
            return reply(kDevice);
        if (value == 0x200)
            return reply(kConfiguration);
    } else if (type == 0xA0 && request == 6 && value >> 8 == 0x29) {
        return reply(kHub);
    } else if (type == 0x80 && request == 0) {
        return reply({1, 0});  // its own power supply
    } else if (type == 0x80 && request == 8) {
        return reply({static_cast<std::uint8_t>(configuration_)});
    } else if (type == 0xA0 && request == 0) {
        return reply({0, 0, 0, 0});  // the hub's own power is good, and nothing about it changes
    } else if (type == 0xA3 && request == 0 && port_of(index)) {
        const std::uint32_t s = port_of(index)->status;
        return reply({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(s >> 8),
                      static_cast<std::uint8_t>(s >> 16), static_cast<std::uint8_t>(s >> 24)});
    } else if (type == 0x00 && request == 5 && value < 128) {
        done = true;  // whoever it is plugged into keeps the address
    } else if (type == 0x00 && request == 9 && value <= 1) {
        configuration_ = value;
        done = true;
    } else if (type == 0x23 && (request == 1 || request == 3) && configuration_) {
        done = feature(request, value, index);
    }
    if (!done) {
        char text[80];
        std::snprintf(text, sizeof text, "request 0x%02X 0x%02X, value 0x%X, index 0x%X", type, request, value, index);
        return refuse(text);
    }
    stage_ = Stage::Done;
    return Answer::Ack;
}

UsbLink::Answer UsbHub::in(unsigned endpoint, Bytes& packet) {
    packet.clear();
    if (endpoint == 0) {
        if (stage_ == Stage::None)
            return Answer::Stall;
        if (stage_ == Stage::Reply)
            packet = std::move(reply_);
        reply_.clear();
        if (stage_ == Stage::Done)
            stage_ = Stage::None;
        return Answer::Ack;
    }
    if (endpoint != 1 || !configuration_)
        return refuse("IN on endpoint " + std::to_string(endpoint));
    std::uint8_t which = 0;
    for (unsigned i = 0; i < kPorts; i++)
        which |= ports_[i].status & kChanges ? 2 << i : 0;
    if (!which)
        return Answer::Nak;
    packet = {which};
    return Answer::Ack;
}

UsbLink::Answer UsbHub::out(unsigned endpoint, ByteSpan packet) {
    if (endpoint == 0 && packet.empty() && stage_ == Stage::Reply) {
        stage_ = Stage::None;
        return Answer::Ack;
    }
    return refuse("OUT of " + std::to_string(packet.size()) + " bytes on endpoint " + std::to_string(endpoint));
}

}  // namespace vitaemu
