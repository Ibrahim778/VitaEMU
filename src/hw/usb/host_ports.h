// A USB host controller with one port: EHCI registers (high speed)
// and, from 0x200, those of its OHCI companion, as their public specifications have them. The
// console has three, for USB ports 0 to 2; port 2's cable to a PC uses the device controller
// (udc.h) instead. EHCI's lists are walked while a high speed device is at the port
// (ehci_lists.h), OHCI's while the port is its own and a device is there (ohci_lists.h).
// docs/hardware/usb.md.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/usb/ehci_lists.h"
#include "hw/usb/ohci_lists.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class UsbHostPorts : public Device {
public:
    static constexpr Addr kSize = 0x1000;
    // memory: where the lists are. now: the time of the processor that asks.
    UsbHostPorts(std::string name, Bus& memory, Diagnostics& diag, Scheduler& scheduler,
                 std::function<Picoseconds()> now);
    ~UsbHostPorts() override;
    UsbHostPorts(const UsbHostPorts&) = delete;
    UsbHostPorts& operator=(const UsbHostPorts&) = delete;
    UsbHostPorts(UsbHostPorts&&) = delete;
    UsbHostPorts& operator=(UsbHostPorts&&) = delete;
    // The one device at the port, or nullptr. It stays there over a reset of the unit, and
    // outlives it or is taken out first. The controller uses its on_change.
    void plug(UsbLink* device);
    void count_bytes() { lists_.count_bytes(); }  // EhciLists

    std::function<void(bool level)> on_ehci_interrupt, on_ohci_interrupt;
    std::function<void()> on_alarm_set;  // an event was put into the scheduler

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t ehci_read(Addr offset) const;
    void ehci_write(Addr offset, std::uint32_t value);
    void ehci_command(std::uint32_t value);
    void ehci_reset();
    void ehci_port(std::uint32_t value);
    void update_port();  // whether the device is there to be seen, and by which of the two
    bool lists_run() const;
    Picoseconds time() const;
    void visit_at(Picoseconds at);
    void arm_visits();
    void visit();
    void host_error(const std::string& why);
    std::uint32_t ohci_read(Addr offset) const;
    void ohci_write(Addr offset, std::uint32_t value);
    void ohci_reset();
    std::uint32_t ohci_frame(Picoseconds at) const;
    void ohci_port(std::uint32_t value);
    void ohci_connect(bool there);
    void ohci_reset_ends();
    bool frames_wanted() const;
    void arm_frames();
    void next_frame();
    void begin_frame();
    void lines();
    void stop(const std::string& why);

    std::string name_;
    Bus& memory_;
    Diagnostics& diag_;
    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;

    struct {
        std::uint32_t command, status, interrupts, frame, periodic, async, configured, port, thresholds;
        Picoseconds started;
    } ehci_{};
    struct {
        std::uint32_t control, status, enabled, area, interval, frame, periodic, threshold, hub_a, hub_b, port;
        Picoseconds started;
    } ohci_{};
    UsbLink* device_ = nullptr;
    bool was_in_ = false;
    EhciLists lists_;
    std::uint64_t visit_event_ = 0;               // the next look at the lists, in the scheduler; 0: none
    Picoseconds visit_due_ = 0, gone_until_ = 0;  // gone_until_: the lists still run for a device pulled out
    bool device_changed_ = false;                 // its on_change asks for a visit, list or not
    std::uint32_t periodic_frame_ = ~0u, sof_frame_ = ~0u;
    OhciLists slow_lists_;
    UsbNode slow_;                   // the device while OHCI's port is enabled
    std::uint64_t frame_event_ = 0;  // in the scheduler; 0: none
    std::uint64_t port_event_ = 0;   // the end of OHCI's reset of the port
    Picoseconds slow_gone_until_ = 0;
    bool ehci_line_ = false, ohci_line_ = false;
};

}  // namespace vitaemu
