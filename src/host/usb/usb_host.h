// The PC's end of the cable: a small USB host. It waits for the console's pull-up, resets the
// bus, enumerates, and hands the MTP pipes to a program. Everything runs on the machine's
// clock; a device that says Nak costs nothing until its on_change.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "core/scheduler.h"
#include "host/usb/mtp_pipe.h"

namespace vitaemu {

class UsbHost {
public:
    // Takes `device.on_change`. The device, scheduler and program outlive the host.
    UsbHost(UsbLink& device, Scheduler& scheduler, MtpProgram& program, UsbLog log);
    ~UsbHost();
    UsbHost(const UsbHost&) = delete;
    UsbHost& operator=(const UsbHost&) = delete;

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
    void service();
    void unplug();
    void after(Picoseconds delay, void (UsbHost::*next)());
    void reset_bus();
    void release_bus();
    void start_enumeration();
    void request(State state, std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t length);
    void answered();
    void refuse(const std::string& why);
    void frames();

    UsbLink& device_;
    Scheduler& scheduler_;
    MtpProgram& program_;
    UsbLog log_;

    State state_ = State::Out;
    UsbControl control_;
    std::unique_ptr<MtpPipe> pipe_;
    MtpEndpoints endpoints_;
    unsigned packet_size_ = 64;  // of endpoint 0
    std::uint16_t vendor_ = 0, product_ = 0, config_length_ = 0;
    std::uint8_t configuration_ = 0;
    std::uint64_t wake_ = 0, timer_ = 0, frame_ = 0;  // scheduled events, 0 for none
};

}  // namespace vitaemu
