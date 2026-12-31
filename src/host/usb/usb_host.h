// The PC's end of the cable: a small USB host. It waits for the console's pull-up, resets the
// bus, enumerates, and hands the MTP pipes to a program. Everything runs on the machine's
// clock; a device that says Nak costs nothing until its on_change.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "core/scheduler.h"
#include "host/usb/mtp_pipe.h"

namespace vitaemu {

class UsbHost {
public:
    // For a device that a processor drives in the middle of its turn, when the scheduler's
    // clock is behind: that processor's time, and who is told that something is due soon.
    struct Turn {
        std::function<Picoseconds()> now;
        std::function<void()> on_alarm_set;
    };
    // Takes `device.on_change`. The device, scheduler and program outlive the host.
    UsbHost(UsbLink& device, Scheduler& scheduler, MtpProgram& program, UsbLog log, Turn turn = {});
    ~UsbHost();
    UsbHost(const UsbHost&) = delete;
    UsbHost& operator=(const UsbHost&) = delete;
    UsbHost(UsbHost&&) = delete;
    UsbHost& operator=(UsbHost&&) = delete;
    // A packet takes the time of its bytes, and not 10 us whatever its size.
    void time_packets() { by_bytes_ = true; }

private:
    enum class State {
        Out,  // no pull-up
        Debounce,
        Reset,
        Recovery,
        DeviceStart,  // the first 8 bytes of the device descriptor
        SetAddress,
        Device,
        ConfigStart,
        Config,
        SetConfiguration,
        Configured,
        Refused,  // not a console: left alone until it goes
    };

    void changed();
    void wake(Picoseconds delay);
    Picoseconds packet(std::size_t bytes) const;
    void service();
    void unplug();
    void after(Picoseconds delay, void (UsbHost::*next)());
    void reset_bus();
    void release_bus();
    void start_enumeration();
    void request(State state, std::uint8_t type, std::uint8_t code, std::uint16_t value, std::uint16_t length);
    void answered();
    void refuse(const std::string& why);
    void frames();

    UsbLink& device_;
    Scheduler& scheduler_;
    MtpProgram& program_;
    UsbLog log_;
    Turn turn_;

    State state_ = State::Out;
    UsbControl control_;
    std::unique_ptr<MtpPipe> pipe_;
    MtpEndpoints endpoints_;
    bool by_bytes_ = false;
    unsigned packet_size_ = 64;  // of endpoint 0
    std::uint16_t vendor_ = 0, product_ = 0, config_length_ = 0;
    std::uint8_t configuration_ = 0;
    std::uint64_t wake_ = 0, timer_ = 0, frame_ = 0;  // scheduled events, 0 for none
};

}  // namespace vitaemu
