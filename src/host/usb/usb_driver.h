// What a PC does with a USB device once it has found one. UsbHost is the port it is plugged into.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>

#include "common/bytes.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

// Where the PC's end says what it does: one line for the user, without a line end.
using UsbLog = std::function<void(const std::string& line)>;

struct UsbDescriptors {
    Bytes device;         // 18 bytes
    Bytes configuration;  // the first one, with all that belongs to it
};

// One driver has the whole device. All is called on the machine's thread.
class UsbDriver {
public:
    enum class Step {
        Idle,   // nothing to do before the device's on_change
        Moved,  // a packet went over the wire
        Later,  // try again after a while
    };
    struct Port {
        std::function<void()> wake;  // there is something to do: step() follows in the port's own time
        // Resets the bus: detached(), and attached() once the device is found again. Not from inside step().
        std::function<void()> reset;
    };

    virtual ~UsbDriver() = default;
    // Why it leaves this device alone, if it does. attached() does not follow then.
    virtual std::optional<std::string> refuses(const UsbDescriptors& /*device*/) const { return std::nullopt; }
    // The device has an address and no configuration yet: that is the driver's to set. `link` lives until detached().
    virtual void attached(UsbLink& link, const UsbDescriptors& device, Port port) = 0;
    virtual void detached() = 0;
    // Moves at most one packet, whose bytes moved() tells.
    virtual Step step() = 0;
    virtual std::size_t moved() const = 0;
};

}  // namespace vitaemu
