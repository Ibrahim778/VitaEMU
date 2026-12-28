#include "hw/usb/host_ports.h"

#include <algorithm>
#include <utility>

#include "common/numbers.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kFrame = 1'000'000'000, kMicroframe = kFrame / 8;

// EHCI: USBCMD, USBSTS, PORTSC.
constexpr std::uint32_t kRun = 1, kReset = 2, kListSize = 0xC, kPeriodic = 0x10, kAsync = 0x20, kDoorbell = 0x40,
                        kCommandBits = 0x00FF0B3D;
constexpr std::uint32_t kHostError = 0x10, kAdvanced = 0x20, kHalted = 0x1000, kStatusEvents = 0x3F, kRollover = 8;
constexpr std::uint32_t kPortChange = 0x04;
constexpr std::uint32_t kConnected = 0x1, kConnectChange = 0x2, kEnabled = 0x4, kEnableChange = 0x8,
                        kOverCurrentChange = 0x20, kResume = 0x40, kSuspend = 0x80, kPortReset = 0x100, kLineK = 0x400,
                        kLineJ = 0x800, kPortPower = 0x1000, kPortCompanions = 0x2000, kPortBits = 0x3DFF;
// How long transfers to a device pulled out still fail, so that the driver hears of them.
constexpr Picoseconds kGone = 100 * kFrame;
// OHCI: HcControl, HcCommandStatus, HcInterruptStatus, HcRhPortStatus.
constexpr std::uint32_t kStates = 0xC0, kOperational = 0x80, kControlFilled = 2, kBulkFilled = 4, kSlowLists = 0x3C;
constexpr std::uint32_t kFrameBegins = 4, kNumberOverflow = 0x20, kHubChanged = 0x40, kMaster = 0x80000000,
                        kInterrupts = 0xC000007F;
constexpr std::uint32_t kThere = 1, kOn = 2, kInReset = 0x10, kPowerOn = 0x100, kLow = 0x200, kConnectChanged = 0x10000,
                        kOnChanged = 0x20000, kResetChanged = 0x100000, kChanges = 0x1F0000;
// The same register as commands: 1 disables, 2 enables, 4 suspends, 8 resumes, 0x10 resets, 0x200 switches off.
constexpr std::uint32_t kTurnOff = 1, kSuspendIt = 4, kResumeIt = 8, kPowerOff = 0x200, kNeedsSomeone = 0x16;
constexpr Picoseconds kSlowReset = 10 * kFrame;  // OpenHCI 1.0a, 7.4.4

}  // namespace

UsbHostPorts::UsbHostPorts(std::string name, Bus& memory, Diagnostics& diag, Scheduler& scheduler,
                           std::function<Picoseconds()> now)
    : name_(std::move(name)),
      memory_(memory),
      diag_(diag),
      scheduler_(scheduler),
      now_(std::move(now)),
      lists_(memory),
      slow_lists_(memory) {
    ehci_reset();
    ohci_reset();
}

UsbHostPorts::~UsbHostPorts() {
    scheduler_.cancel(frame_event_);
    scheduler_.cancel(visit_event_);
    scheduler_.cancel(port_event_);
    if (device_)
        device_->on_change = nullptr;
}

void UsbHostPorts::plug(UsbLink* device) {
    if (device == device_)
        return;
    if (device_) {
        device_->on_change = nullptr;
        device_ = nullptr;
        update_port();
    }
    device_ = device;
    if (device_) {
        device_->on_change = [this] {
            device_changed_ = true;
            visit_at((time() / kMicroframe + 1) * kMicroframe);
        };
    }
    update_port();
    lines();
    arm_visits();
    arm_frames();
}

void UsbHostPorts::reset() {
    if (device_ && ohci_.port & kInReset)
        device_->end_bus_reset();
    scheduler_.cancel(port_event_);
    port_event_ = 0;
    ohci_.port = 0;
    slow_gone_until_ = 0;
    ehci_reset();
    ohci_reset();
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
    arm_visits();
    arm_frames();
}

void UsbHostPorts::lines() {
    const bool ehci = ehci_.status & ehci_.interrupts;
    const bool ohci = (ohci_.enabled & kMaster) && (ohci_.status & ohci_.enabled);
    if (std::exchange(ehci_line_, ehci) != ehci && on_ehci_interrupt)
        on_ehci_interrupt(ehci);
    if (std::exchange(ohci_line_, ohci) != ohci && on_ohci_interrupt)
        on_ohci_interrupt(ohci);
}

// ---- EHCI

void UsbHostPorts::ehci_reset() {
    if (device_ && ehci_.port & kPortReset)
        device_->end_bus_reset();
    scheduler_.cancel(visit_event_);
    visit_event_ = 0;
    gone_until_ = 0;
    device_changed_ = false;
    periodic_frame_ = sof_frame_ = ~0u;
    lists_.bus_reset();
    ehci_ = {};
    ehci_.command = 0x00080000;
    ehci_.port = kPortCompanions;
    update_port();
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
        const std::uint64_t passed =
            ehci_.command & kRun && now_() > ehci_.started ? (now_() - ehci_.started) / kMicroframe : 0;
        return (ehci_.frame + passed) & 0x3FFF;
    }
    case 0x24: return ehci_.periodic;
    case 0x28: return ehci_.async;
    case 0x50: return ehci_.configured;
    case 0x54: {
        // A high speed device pulls up D+ like a full speed one until the bus is reset, a slow one D-.
        if ((ehci_.port & (kConnected | kEnabled | kPortReset)) != kConnected)
            return ehci_.port;
        return ehci_.port | (device_->speed() == UsbLink::Speed::Low ? kLineK : kLineJ);
    }
    case 0x94: return ehci_.thresholds;  // Synopsys' packet buffer thresholds
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ehci_write(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x10: {
        ehci_command(value);
        return;
    }
    case 0x14: ehci_.status &= ~(value & kStatusEvents); return;
    case 0x18:
        if (value & kRollover) {
            stop("the interrupt of the frame list's rollover is not modelled");
            return;
        }
        ehci_.interrupts = value & kStatusEvents;
        return;
    case 0x24: ehci_.periodic = value & ~0xFFFu; return;
    case 0x28: ehci_.async = value & ~0x1Fu; return;
    case 0x50:
        ehci_.configured = value & 1;
        ehci_.port = (ehci_.port & ~kPortCompanions) | (ehci_.configured ? 0 : kPortCompanions);
        update_port();
        return;
    case 0x54: {
        ehci_port(value);
        return;
    }
    case 0x94: ehci_.thresholds = value; return;
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ehci_command(std::uint32_t value) {
    if (value & kReset) {
        ehci_reset();
        return;
    }
    if (value & ~(kCommandBits | kDoorbell)) {
        stop("unknown command " + hex_number(value));
        return;
    }
    const std::uint32_t frame = ehci_read(0x1C);
    if ((value ^ ehci_.command) & kRun) {
        ehci_.frame = frame;
        ehci_.started = now_();
    }
    // The doorbell is the controller's to clear, when it is in the list; until then it waits
    // (docs/STANDINS.md, 227).
    ehci_.command = value | (ehci_.command & kDoorbell);
    if (ehci_.command & kDoorbell && value & kRun && value & kAsync) {
        ehci_.command &= ~kDoorbell;
        ehci_.status |= kAdvanced;  // nothing of a queue head is kept between visits
    }
}

// The change bits are cleared by a 1; enable only by a 0; connect and line state are not written.
void UsbHostPorts::ehci_port(std::uint32_t value) {
    if ((value & kPortReset) && !(ehci_.port & (kConnected | kPortReset))) {
        stop("the reset of an empty port");
        return;
    }
    if (device_) {
        if (value & ~kPortBits) {
            stop("unknown bits in the port's register " + hex_number(value));
            return;
        }
        if (value & (kResume | kSuspend)) {
            stop("suspending the port is not modelled");
            return;
        }
    }
    const bool was_reset = ehci_.port & kPortReset;
    ehci_.port &= ~(value & (kConnectChange | kEnableChange | kOverCurrentChange));
    ehci_.port = (ehci_.port & ~(kPortPower | kPortCompanions)) | (value & (kPortPower | kPortCompanions));
    if (!(value & kEnabled))
        ehci_.port &= ~kEnabled;
    update_port();
    if (!(ehci_.port & kConnected))
        return;
    if (value & kPortReset && !was_reset) {
        ehci_.port = (ehci_.port & ~kEnabled) | kPortReset;
        gone_until_ = 0;
        lists_.bus_reset();
        device_->begin_bus_reset();
    } else if (!(value & kPortReset) && was_reset) {
        // The port enables itself for a high speed device. Any other one is for the companion.
        ehci_.port = (ehci_.port & ~kPortReset) | (device_->speed() == UsbLink::Speed::High ? kEnabled : 0);
        device_->end_bus_reset();
    }
}

void UsbHostPorts::update_port() {
    const bool in = device_ && device_->pulled_up();
    if (std::exchange(was_in_, in) && !in && ehci_.configured)
        ehci_.port &= ~kPortCompanions;  // the companion had the port for this device only (EHCI 1.0, 4.2.2)
    ohci_connect(in && ehci_.port & kPortCompanions && ohci_.port & kPowerOn);
    const bool powered = (ehci_.port & (kPortPower | kPortCompanions)) == kPortPower;
    const bool there = powered && in;
    if (there == bool(ehci_.port & kConnected))
        return;
    if (ehci_.port & kEnabled)
        gone_until_ = time() + kGone;
    ehci_.port &= ~(kConnected | kEnabled | kPortReset);
    if (there)
        ehci_.port |= kConnected;
    if (powered) {  // a port without power, or the companion's, tells of nothing
        ehci_.port |= kConnectChange;
        ehci_.status |= kPortChange;
    } else {
        gone_until_ = 0;
    }
}

// ---- EHCI's lists

bool UsbHostPorts::lists_run() const {
    return ehci_.command & kRun && ehci_.command & (kPeriodic | kAsync) &&
           (ehci_.port & kEnabled || time() < gone_until_);
}

// The asking processor's time may be ahead of the scheduler's.
Picoseconds UsbHostPorts::time() const { return std::max(now_(), scheduler_.now()); }

void UsbHostPorts::visit_at(Picoseconds at) {
    if (visit_event_ && visit_due_ <= at)
        return;
    scheduler_.cancel(visit_event_);
    visit_due_ = at;
    visit_event_ = scheduler_.schedule(at - scheduler_.now(), [this] { visit(); });
    if (on_alarm_set)
        on_alarm_set();
}

void UsbHostPorts::arm_visits() {
    if (lists_run()) {
        if (!visit_event_)
            visit_at(time() + kMicroframe);
    } else if (!device_changed_) {
        scheduler_.cancel(visit_event_);
        visit_event_ = 0;
    }
}

// Soon again while something moves, else once a frame; a device's on_change brings the next one forward.
void UsbHostPorts::visit() {
    visit_event_ = 0;
    device_changed_ = false;
    update_port();
    bool moved = false;
    if (lists_run()) {
        UsbLink* device = ehci_.port & kEnabled ? device_ : nullptr;
        const std::uint32_t frame = ehci_read(0x1C) >> 3;
        if (device && frame != sof_frame_ && device->wants_frames()) {
            sof_frame_ = frame;
            device->start_of_frame(frame & 0x7FF);
        }
        EhciLists::Pass pass = lists_.pass();
        try {
            if (ehci_.command & kPeriodic && frame != periodic_frame_) {
                const std::uint32_t size = (ehci_.command & kListSize) >> 2;
                if (size == 3) {
                    stop("a reserved size of the frame list");
                    return;
                }
                periodic_frame_ = frame;
                lists_.periodic(ehci_.periodic + 4 * (frame % (1024u >> size)), device, pass);
            }
            if (ehci_.command & kAsync)
                lists_.asynchronous(ehci_.async, device, pass);
        } catch (const EhciHostError& error) {
            host_error(error.what());
        } catch (const EhciFault& fault) {
            stop(fault.what());
            return;
        }
        ehci_.status |= pass.status;
        moved = pass.moved;
    }
    lines();
    arm_frames();
    if (lists_run())
        visit_at(time() + (moved ? kMicroframe : kFrame));
}

// It stops by itself, until software has it run again (EHCI 1.0, 2.3.2).
void UsbHostPorts::host_error(const std::string& why) {
    diag_.event(Channel::Event, name_ + ": a host system error, it halts: " + why);
    ehci_command(ehci_.command & ~kRun);
    ehci_.status |= kHostError;
}

// ---- OHCI

// The controller's own reset leaves the root hub, which is the port, as it is.
void UsbHostPorts::ohci_reset() {
    scheduler_.cancel(frame_event_);
    frame_event_ = 0;
    slow_lists_.reset();
    const std::uint32_t port = ohci_.port;
    ohci_ = {};
    ohci_.interval = 0x2EDF;
    ohci_.threshold = 0x628;
    ohci_.hub_a = 1;
    ohci_.port = port;
}

std::uint32_t UsbHostPorts::ohci_frame(Picoseconds at) const {
    const bool runs = (ohci_.control & kStates) == kOperational;
    return (ohci_.frame + (runs && at > ohci_.started ? (at - ohci_.started) / kFrame : 0)) & 0xFFFF;
}

std::uint32_t UsbHostPorts::ohci_read(Addr offset) const {
    switch (offset) {
    case 0x200: return 0x10;  // version 1.0
    case 0x204: return ohci_.control;
    case 0x208:  // a reset is over at once
        return (slow_lists_.control.filled ? kControlFilled : 0) | (slow_lists_.bulk.filled ? kBulkFilled : 0);
    case 0x20C: return ohci_.status;
    case 0x210:
    case 0x214: return ohci_.enabled;
    case 0x218: return ohci_.area;
    case 0x220: return slow_lists_.control.head;
    case 0x224: return slow_lists_.control.current;
    case 0x228: return slow_lists_.bulk.head;
    case 0x22C: return slow_lists_.bulk.current;
    case 0x230: return slow_lists_.done_head();
    case 0x234: return ohci_.interval;
    case 0x23C: return ohci_frame(now_());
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
        const std::uint32_t frame = ohci_frame(now_());
        if ((value & kStates) != (ohci_.control & kStates)) {
            if (value & 0x40 && ohci_.port & kThere)  // resume and suspend
            {
                stop("suspending or resuming the bus is not modelled");
                return;
            }
            ohci_.frame = frame;
            ohci_.started = now_();
        }
        ohci_.control = value & 0x7FF;
        break;
    }
    case 0x208:
        if (value & 1) {
            ohci_reset();
            return;
        }
        slow_lists_.control.filled |= (value & kControlFilled) != 0;
        slow_lists_.bulk.filled |= (value & kBulkFilled) != 0;
        return;
    case 0x20C: ohci_.status &= ~value; break;
    case 0x210: ohci_.enabled |= value & kInterrupts; break;
    case 0x214: ohci_.enabled &= ~value; break;
    case 0x218: ohci_.area = value & ~0xFFu; return;
    case 0x220: slow_lists_.control.head = value & ~0xFu; return;
    case 0x224: slow_lists_.control.current = value & ~0xFu; return;
    case 0x228: slow_lists_.bulk.head = value & ~0xFu; return;
    case 0x22C: slow_lists_.bulk.current = value & ~0xFu; return;
    case 0x234: ohci_.interval = value; return;
    case 0x240: ohci_.periodic = value & 0x3FFF; return;
    case 0x244: ohci_.threshold = value & 0xFFF; return;
    case 0x248: ohci_.hub_a = (value & 0xFF001B00) | 1; return;
    case 0x24C: ohci_.hub_b = value; return;
    case 0x254: {
        ohci_port(value);
        return;
    }
    default: throw UnmappedOffset(name(), offset);
    }
}

void UsbHostPorts::ohci_port(std::uint32_t value) {
    ohci_.port &= ~(value & kChanges);
    if (value & kPowerOff)
        ohci_.port &= ~kPowerOn;
    if (value & kPowerOn)
        ohci_.port |= kPowerOn;
    update_port();
    if (!(ohci_.port & kThere)) {
        if (value & kNeedsSomeone) {  // enable, suspend or reset: nobody is there
            ohci_.port |= kConnectChanged;
            ohci_.status |= kHubChanged;
        }
        return;
    }
    if (value & (kSuspendIt | kResumeIt)) {
        stop("suspending the companion's port is not modelled");
        return;
    }
    if (value & kTurnOff)
        ohci_.port &= ~kOn;
    if (value & kOn && !(ohci_.port & kInReset))
        ohci_.port |= kOn;
    if (value & kInReset && !(ohci_.port & kInReset)) {
        ohci_.port = (ohci_.port & ~kOn) | kInReset;
        slow_.reset();
        device_->begin_bus_reset();
        port_event_ = scheduler_.schedule(time() + kSlowReset - scheduler_.now(), [this] { ohci_reset_ends(); });
        if (on_alarm_set)
            on_alarm_set();
    }
}

// The hub ends a reset by itself, and enables the port.
void UsbHostPorts::ohci_reset_ends() {
    port_event_ = 0;
    if (device_->speed() == UsbLink::Speed::High && !device_->fall_back()) {
        stop("a device that knows only high speed is at the companion's port");
        return;
    }
    device_->end_bus_reset();
    ohci_.port = (ohci_.port & ~kInReset) | kOn | kResetChanged;
    ohci_.status |= kHubChanged;
    lines();
    arm_frames();
}

// A device comes to the companion's port or leaves it: plugged, handed over, or its power switched.
void UsbHostPorts::ohci_connect(bool there) {
    if (there == bool(ohci_.port & kThere))
        return;
    scheduler_.cancel(port_event_);
    port_event_ = 0;
    if (ohci_.port & kInReset && device_)
        device_->end_bus_reset();
    if (ohci_.port & kOn) {
        ohci_.port |= kOnChanged;
        slow_gone_until_ = time() + kGone;
    }
    ohci_.port &= ~(kThere | kOn | kInReset | kLow);
    if (there)
        ohci_.port |= kThere | (device_->speed() == UsbLink::Speed::Low ? kLow : 0);
    ohci_.port |= kConnectChanged;
    ohci_.status |= kHubChanged;
}

// Frames are events only while somebody is there to be served, a transfer waits, or software
// wants to hear of them. Otherwise nothing changes but the frame number.
bool UsbHostPorts::frames_wanted() const {
    if ((ohci_.control & kStates) != kOperational)
        return false;
    const bool work = ohci_.port & kThere || slow_lists_.control.filled || slow_lists_.bulk.filled ||
                      slow_lists_.done_head() || time() < slow_gone_until_;
    return ohci_.enabled & (kFrameBegins | kNumberOverflow) || (ohci_.control & kSlowLists && work);
}

void UsbHostPorts::arm_frames() {
    if (!frames_wanted()) {
        scheduler_.cancel(frame_event_);
        frame_event_ = 0;
    } else if (!frame_event_) {
        next_frame();
    }
}

void UsbHostPorts::next_frame() {
    const Picoseconds now = time();
    const Picoseconds passed = now > ohci_.started ? now - ohci_.started : 0;
    const Picoseconds at = ohci_.started + (passed / kFrame + 1) * kFrame;
    frame_event_ = scheduler_.schedule(at - scheduler_.now(), [this] {
        frame_event_ = 0;
        begin_frame();
        arm_frames();
        lines();
    });
    if (on_alarm_set)
        on_alarm_set();
}

void UsbHostPorts::begin_frame() {
    const std::uint32_t number = ohci_frame(scheduler_.now());
    ohci_.status |= kFrameBegins | (number & 0x7FFF ? 0 : kNumberOverflow);
    if (!(ohci_.control & kSlowLists))
        return;
    slow_.link = ohci_.port & kOn ? device_ : nullptr;
    if (slow_.link && slow_.link->wants_frames())
        slow_.link->start_of_frame(number & 0x7FF);
    OhciLists::Frame frame;
    frame.number = number;
    frame.switches = ohci_.control;
    frame.done_free = !(ohci_.status & OhciLists::kDoneWritten);
    frame.others = ohci_.status & ohci_.enabled;
    try {
        ohci_.status |= slow_lists_.frame(ohci_.area, frame, slow_);
    } catch (const OhciFault& fault) {
        stop(fault.what());
    }
}

}  // namespace vitaemu
