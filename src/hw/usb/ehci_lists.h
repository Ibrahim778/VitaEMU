// An EHCI controller's lists of transfers in memory, for the one device at its port. Public
// specification: EHCI 1.0, chapters 3 and 4. Queue heads and their transfer descriptors only;
// nothing of them is kept between two visits but what is in memory.
#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>

#include "core/bus.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

// Something in the lists that is wrong, or that is not modelled.
struct EhciFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class EhciLists {
public:
    static constexpr unsigned kPackets = 13;  // of 512 bytes, the most a microframe holds (USB 2.0, 5.8.4)
    static constexpr std::uint32_t kTransferred = 1, kFailed = 2;  // USBSTS: USBINT, USBERRINT

    // One visit of the lists.
    struct Pass {
        unsigned packets = kPackets;  // still free
        std::uint32_t status = 0;     // bits for USBSTS
        bool moved = false;           // something was answered, or failed
    };

    explicit EhciLists(Bus& memory) : memory_(memory) {}
    // The device is at address 0 again.
    void bus_reset() { address_ = 0, next_address_ = kNone; }
    // device: who answers, or nullptr for nobody. Both throw EhciFault.
    void asynchronous(Addr head, UsbLink* device, Pass& pass);
    void periodic(Addr entry, UsbLink* device, Pass& pass);  // entry: this frame's in the frame list

private:
    static constexpr unsigned kNone = 0x100;
    template <std::size_t N>
    std::array<std::uint32_t, N> words(Addr at) const;
    void store(Addr at, std::uint32_t value);
    void serve(Addr at, bool periodic, UsbLink* device, Pass& pass);
    void transact(std::array<std::uint32_t, 12>& head, bool periodic, UsbLink* device, Pass& pass);
    void buffer(std::array<std::uint32_t, 12>& head, std::uint8_t* data, std::uint32_t size, bool to_memory);

    Bus& memory_;
    // The device's address as far as it can be seen: SET_ADDRESS goes through here.
    unsigned address_ = 0, next_address_ = kNone;
};

}  // namespace vitaemu
