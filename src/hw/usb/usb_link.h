// A USB cable as the host sees it: what it can do to the device at the other end.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "common/bytes.h"

namespace vitaemu {

class UsbNode;

// The device answers at once; how long a packet takes on the wire is the host's to say
// (it schedules its next one later). Every packet the device takes or gives is
// acknowledged, so the data toggles are the device's own affair.
class UsbLink {
public:
    enum class Speed { Low, Full, High };  // 1.5, 12 and 480 Mbit/s
    enum class Answer {
        Ack,
        Nak,    // not now: ask again after on_change
        Stall,  // the endpoint is halted, or the request is refused
    };

    virtual ~UsbLink() = default;
    // The device has its pull-up on: it wants to be seen. False with the cable out.
    virtual bool pulled_up() const = 0;
    // The host holds the bus in reset, then lets go. After the second call the device is at
    // address 0 and at its `speed()`, or at full speed if fall_back() came between the two.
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

    // What the next in() or out() belongs to: `left` bytes are to go, those of its own packet included, in packets of
    // `largest`. Only a device that is far away wants to know, to move them all at once.
    // An isochronous one has a packet for each frame and no handshake: Nak is a device that says nothing.
    struct Transfer {
        std::size_t left = 0, largest = 0;
        bool isochronous = false;
    };
    virtual void expect(const Transfer& /*transfer*/) {}

    // The fastest it can do. A low speed device pulls up the other data line, so that is seen at once.
    virtual Speed speed() const { return Speed::High; }
    // Only for a high speed device, while the bus is in reset: whoever drives the reset knows
    // no high speed, so it goes on at full speed until the next one. False: it cannot.
    virtual bool fall_back() { return false; }
    // For a hub, which passes packets on: the device with this address behind it, or nullptr.
    virtual UsbNode* behind(unsigned /*address*/) { return nullptr; }

    // Called when the pull-up changes, or when an endpoint that said Nak may answer
    // otherwise now. It comes from inside the device: the host only makes a note or
    // schedules something, and calls nothing here.
    std::function<void()> on_change;
};

}  // namespace vitaemu
