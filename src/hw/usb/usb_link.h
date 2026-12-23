// A USB cable as the host sees it: what it can do to the device at the other end.
#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "common/bytes.h"

namespace vitaemu {

// The device answers at once; how long a packet takes on the wire is the host's to say
// (it schedules its next one later). Every packet the device takes or gives is
// acknowledged, so the data toggles are the device's own affair.
class UsbLink {
public:
    enum class Answer {
        Ack,
        Nak,    // not now: ask again after on_change
        Stall,  // the endpoint is halted, or the request is refused
    };

    virtual ~UsbLink() = default;
    // The device has its pull-up on: it wants to be seen. False with the cable out.
    virtual bool pulled_up() const = 0;
    // The host holds the bus in reset, then lets go. After the second call the device is at
    // address 0 and at high speed.
    virtual void begin_bus_reset() = 0;
    virtual void end_bus_reset() = 0;
    // Somebody listens for frames. The host may leave them out while nobody does; on_change
    // tells when this changes.
    virtual bool wants_frames() const = 0;
    virtual void start_of_frame(unsigned number) = 0;  // 0 to 2047
    // A SETUP packet to endpoint 0. A device always takes one; Stall if the bus was never reset.
    virtual Answer setup(std::span<const std::uint8_t, 8> packet) = 0;
    // One IN packet of an endpoint, 0 to 15: with Ack `packet` is what came, which may be empty.
    virtual Answer in(unsigned endpoint, Bytes& packet) = 0;
    // One OUT packet, at most the endpoint's packet size; it may be empty.
    virtual Answer out(unsigned endpoint, ByteSpan packet) = 0;

    // Called when the pull-up changes, or when an endpoint that said Nak may answer
    // otherwise now. It comes from inside the device: the host only makes a note or
    // schedules something, and calls nothing here.
    std::function<void()> on_change;
};

}  // namespace vitaemu
