// A USB host controller with nothing plugged into its one port: EHCI registers (high speed)
// and, from 0x200, those of its OHCI companion, as their public specifications have them. The
// console has three, for USB ports 0 to 2; port 2's cable to a PC uses the device controller
// (udc.h) instead. The lists in memory are not walked: with an empty port nothing can be in
// them. docs/hardware/usb.md.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class UsbHostPorts : public Device {
public:
    static constexpr Addr kSize = 0x1000;
    // memory: where the lists are. now: the time of the processor that asks.
    UsbHostPorts(std::string name, Bus& memory, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now);
    ~UsbHostPorts() override;
    // The one device at the port, a high-speed one, or nullptr. It stays there over a reset of the
    // unit, and outlives it or is taken out first. The controller uses its on_change.
    void plug(UsbLink* device);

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
    std::uint32_t ohci_read(Addr offset) const;
    void ohci_write(Addr offset, std::uint32_t value);
    void ohci_reset();
    std::uint32_t ohci_frame() const;
    void next_frame();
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
        std::uint32_t control, status, enabled, area, control_head, bulk_head, interval, frame, periodic, threshold,
            hub_a, hub_b, port;
        Picoseconds started;
    } ohci_{};
    UsbLink* device_ = nullptr;
    std::uint64_t frame_event_ = 0;  // in the scheduler; 0: none
    bool ehci_line_ = false, ohci_line_ = false;
};

}  // namespace vitaemu
