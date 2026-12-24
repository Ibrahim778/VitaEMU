#include "hw/usb/host_ports.h"

#include <cstdio>
#include <utility>


namespace vitaemu {

namespace {

constexpr Picoseconds kFrame = 1'000'000'000, kMicroframe = kFrame / 8;

// EHCI: USBCMD, USBSTS, PORTSC.
constexpr std::uint32_t kRun = 1, kReset = 2, kListSize = 0xC, kPeriodic = 0x10, kAsync = 0x20, kDoorbell = 0x40,
                        kCommandBits = 0x00FF0B3D;
constexpr std::uint32_t kAdvanced = 0x20, kHalted = 0x1000, kStatusEvents = 0x3F, kRollover = 8;
constexpr std::uint32_t kPortReset = 0x100, kPortPower = 0x1000, kPortCompanions = 0x2000;
// OHCI: HcControl, HcCommandStatus, HcInterruptStatus, HcRhPortStatus.
constexpr std::uint32_t kStates = 0xC0, kOperational = 0x80, kFilled = 6;
constexpr std::uint32_t kFrameBegins = 4, kHubChanged = 0x40, kMaster = 0x80000000, kInterrupts = 0xC000007F;
constexpr std::uint32_t kPowerOn = 0x100, kPowerOff = 0x200, kNeedsSomeone = 0x16, kConnectChanged = 0x10000, kChanges = 0x1F0000;

std::string hex(std::uint32_t value) {
    char text[11];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(value));
    return text;
}

}  // namespace

UsbHostPorts::UsbHostPorts(std::string name, Bus& memory, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now)
    : name_(std::move(name)), memory_(memory), diag_(diag), scheduler_(scheduler), now_(std::move(now)) {
    ehci_reset();
    ohci_reset();
}

UsbHostPorts::~UsbHostPorts() { scheduler_.cancel(frame_event_); }

void UsbHostPorts::plug(UsbLink* device) { device_ = device; }

void UsbHostPorts::reset() {
    ehci_reset();
    ohci_reset();
    ohci_.port = 0;
    lines();
}

void UsbHostPorts::stop(const std::string& why) { diag_.stop("usb host", name_ + ": " + why); }

std::uint32_t UsbHostPorts::read(Addr offset, unsigned size) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    return offset < 0x200 ? ehci_read(offset) : ohci_read(offset);
}

void UsbHostPorts::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    offset < 0x200 ? ehci_write(offset, value) : ohci_write(offset, value);
    lines();
}

void UsbHostPorts::lines() {
    const bool ehci = ehci_.status & ehci_.interrupts, ohci = (ohci_.enabled & kMaster) && (ohci_.status & ohci_.enabled);
    if (std::exchange(ehci_line_, ehci) != ehci && on_ehci_interrupt)
        on_ehci_interrupt(ehci);
    if (std::exchange(ohci_line_, ohci) != ohci && on_ohci_interrupt)
        on_ohci_interrupt(ohci);
}

// ---- EHCI

void UsbHostPorts::ehci_reset() {
    ehci_ = {};
    ehci_.command = 0x00080000;
    ehci_.port = kPortCompanions;
}

std::uint32_t UsbHostPorts::ehci_read(Addr offset) const {
    switch (offset) {
    case 0x00: return 0x01000010;  // version 1.0; the operational registers begin at 0x10
    case 0x04: return 0x00001111;  // one port with a power switch, one companion
    case 0x10: return ehci_.command;
    case 0x14: {
        const bool runs = ehci_.command & kRun;
        return ehci_.status | (runs ? (ehci_.command & (kPeriodic | kAsync)) << 10 : kHalted);
    }
    case 0x18: return ehci_.interrupts;
    case 0x1C: {
        const std::uint64_t passed = ehci_.command & kRun && now_() > ehci_.started ? (now_() - ehci_.started) / kMicroframe : 0;
        return (ehci_.frame + passed) & 0x3FFF;
    }
    case 0x24: return ehci_.periodic;
    case 0x28: return ehci_.async;
    case 0x50: return ehci_.configured;
    case 0x54: return ehci_.port;
    case 0x94: return ehci_.thresholds;  // Synopsys' packet buffer thresholds
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ehci_write(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x10: return ehci_command(value);
    case 0x14: ehci_.status &= ~(value & kStatusEvents); return;
    case 0x18:
        if (value & kRollover)
            return stop("the interrupt of the frame list's rollover is not modelled");
        ehci_.interrupts = value & kStatusEvents;
        return;
    case 0x24: ehci_.periodic = value & ~0xFFFu; return;
    case 0x28: ehci_.async = value & ~0x1Fu; return;
    case 0x50:
        ehci_.configured = value & 1;
        ehci_.port = (ehci_.port & ~kPortCompanions) | (ehci_.configured ? 0 : kPortCompanions);
        return;
    case 0x54:
        if (value & kPortReset)
            return stop("the reset of an empty port");
        ehci_.port = value & (kPortPower | kPortCompanions);
        return;
    case 0x94: ehci_.thresholds = value; return;
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ehci_command(std::uint32_t value) {
    if (value & kReset)
        return ehci_reset();
    if (value & ~(kCommandBits | kDoorbell))
        return stop("unknown command " + hex(value));
    const std::uint32_t frame = ehci_read(0x1C);
    if ((value ^ ehci_.command) & kRun) {
        ehci_.frame = frame;
        ehci_.started = now_();
    }
    ehci_.command = value & ~kDoorbell;
    if (value & kDoorbell) {
        if (!(value & kRun) || !(value & kAsync))
            return stop("the asynchronous list's doorbell while the list does not run");
        ehci_.status |= kAdvanced;  // nothing is held of a list without transfers
    }
}

// ---- OHCI

// The controller's own reset leaves the root hub, which is the port, as it is.
void UsbHostPorts::ohci_reset() {
    scheduler_.cancel(frame_event_);
    frame_event_ = 0;
    const std::uint32_t port = ohci_.port;
    ohci_ = {};
    ohci_.interval = 0x2EDF;
    ohci_.threshold = 0x628;
    ohci_.hub_a = 1;
    ohci_.port = port;
}

std::uint32_t UsbHostPorts::ohci_frame() const {
    const bool runs = (ohci_.control & kStates) == kOperational;
    return (ohci_.frame + (runs && now_() > ohci_.started ? (now_() - ohci_.started) / kFrame : 0)) & 0xFFFF;
}

std::uint32_t UsbHostPorts::ohci_read(Addr offset) const {
    switch (offset) {
    case 0x200: return 0x10;  // version 1.0
    case 0x204: return ohci_.control;
    case 0x208: return 0;     // a reset is over at once, and no list has anything in it
    case 0x20C: return ohci_.status;
    case 0x210:
    case 0x214: return ohci_.enabled;
    case 0x218: return ohci_.area;
    case 0x220: return ohci_.control_head;
    case 0x228: return ohci_.bulk_head;
    case 0x234: return ohci_.interval;
    case 0x23C: return ohci_frame();
    case 0x240: return ohci_.periodic;
    case 0x244: return ohci_.threshold;
    case 0x248: return ohci_.hub_a;
    case 0x24C: return ohci_.hub_b;
    case 0x254: return ohci_.port;
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ohci_write(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x204: {
        const std::uint32_t frame = ohci_frame();
        if ((value & kStates) != (ohci_.control & kStates)) {
            ohci_.frame = frame;
            ohci_.started = now_();
        }
        ohci_.control = value & 0x7FF;
        break;
    }
    case 0x208:
        if (value & 1)
            return ohci_reset();
        if (value & kFilled)
            stop("a transfer for an empty port");
        return;
    case 0x20C: ohci_.status &= ~value; break;
    case 0x210: ohci_.enabled |= value & kInterrupts; break;
    case 0x214: ohci_.enabled &= ~value; break;
    case 0x218: ohci_.area = value & ~0xFFu; return;
    case 0x220: ohci_.control_head = value & ~0xFu; return;
    case 0x228: ohci_.bulk_head = value & ~0xFu; return;
    case 0x234: ohci_.interval = value; return;
    case 0x240: ohci_.periodic = value & 0x3FFF; return;
    case 0x244: ohci_.threshold = value & 0xFFF; return;
    case 0x248: ohci_.hub_a = (value & 0xFF001B00) | 1; return;
    case 0x24C: ohci_.hub_b = value; return;
    case 0x254:
        ohci_.port &= ~(value & kChanges);
        if (value & kPowerOff)
            ohci_.port &= ~kPowerOn;
        if (value & kPowerOn)
            ohci_.port |= kPowerOn;
        if (value & kNeedsSomeone) {  // enable, suspend or reset: nobody is there
            ohci_.port |= kConnectChanged;
            ohci_.status |= kHubChanged;
        }
        return;
    default: throw UnmappedOffset(name(), offset);
    }
    // The beginnings of the frames are events only as long as somebody wants to know.
    const bool wanted = (ohci_.control & kStates) == kOperational && (ohci_.enabled & kFrameBegins);
    if (!wanted) {
        scheduler_.cancel(frame_event_);
        frame_event_ = 0;
    } else if (!frame_event_) {
        next_frame();
    }
}

void UsbHostPorts::next_frame() {
    const Picoseconds now = scheduler_.now(), passed = now > ohci_.started ? now - ohci_.started : 0;
    const Picoseconds at = ohci_.started + (passed / kFrame + 1) * kFrame;
    frame_event_ = scheduler_.schedule(at - now, [this] {
        ohci_.status |= kFrameBegins;
        next_frame();
        lines();
    });
    if (on_alarm_set)
        on_alarm_set();
}

}  // namespace vitaemu
