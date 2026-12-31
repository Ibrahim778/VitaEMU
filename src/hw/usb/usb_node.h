// A device on a bus together with the address it has been given. A UsbLink does not look at
// addresses, so whoever it is plugged into watches SET_ADDRESS go by.
#pragma once

#include "hw/usb/usb_link.h"

namespace vitaemu {

class UsbNode {
public:
    UsbLink* link = nullptr;  // nullptr: nobody

    // The bus was reset: address 0 again.
    void reset() {
        address_ = 0;
        next_ = kNone;
    }
    // Who answers to `address`: this one, or one behind it if it is a hub.
    UsbNode* find(unsigned address) {
        if (!link)
            return nullptr;
        return address == address_ ? this : link->behind(address);
    }

    UsbLink::Answer setup(std::span<const std::uint8_t, 8> packet) {
        next_ = packet[0] == 0 && packet[1] == kSetAddress ? packet[2] & 0x7F : kNone;
        return link->setup(packet);
    }
    void expect(const UsbLink::Transfer& transfer) const { link->expect(transfer); }
    UsbLink::Answer in(unsigned endpoint, Bytes& packet) {
        const UsbLink::Answer answer = link->in(endpoint, packet);
        // The address counts from the end of the status stage on.
        if (answer == UsbLink::Answer::Ack && !endpoint && next_ != kNone) {
            address_ = next_;
            next_ = kNone;
        }
        return answer;
    }
    UsbLink::Answer out(unsigned endpoint, ByteSpan packet) const { return link->out(endpoint, packet); }

private:
    static constexpr unsigned kNone = 0x100, kSetAddress = 5;
    unsigned address_ = 0, next_ = kNone;
};

}  // namespace vitaemu
