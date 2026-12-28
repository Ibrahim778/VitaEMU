// An EHCI controller's lists of transfers in memory, for the one device at its port. Public
// specification: EHCI 1.0, chapters 3 and 4. Queue heads and their transfer descriptors only;
// nothing of them is kept between two visits but what is in memory.
#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>

#include "core/bus.h"
#include "hw/usb/usb_node.h"

namespace vitaemu {

// Something in the lists that is wrong, or that is not modelled.
struct EhciFault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// No memory answers where the lists lead: a host system error, at which a controller halts.
struct EhciHostError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class EhciLists {
public:
    static constexpr unsigned kPackets = 13;  // of 512 bytes, the most a microframe holds (USB 2.0, 5.8.4)
    static constexpr unsigned kBytes = 7500,
                              kPacketBytes = 55;  // what it holds, and a packet takes of it besides its data
    static constexpr std::uint32_t kTransferred = 1, kFailed = 2;  // USBSTS: USBINT, USBERRINT

    // One visit of the lists.
    struct Pass {
        unsigned left = kPackets;  // of the microframe: packets, or bytes if they are counted
        std::uint32_t status = 0;  // bits for USBSTS
        bool moved = false;        // something was answered, or failed
    };

    explicit EhciLists(Bus& memory) : memory_(memory) {}
    // The device is at address 0 again.
    void bus_reset() { node_.reset(); }
    // A packet takes the room of its bytes, so that small ones are more than 13 in a microframe.
    void count_bytes() { bytes_ = true; }
    Pass pass() const { return {bytes_ ? kBytes : kPackets}; }
    // device: who answers, or nullptr for nobody. Both throw EhciFault and EhciHostError.
    void asynchronous(Addr head, UsbLink* device, Pass& pass);
    void periodic(Addr entry, UsbLink* device, Pass& pass);  // entry: this frame's in the frame list

private:
    template <std::size_t N>
    std::array<std::uint32_t, N> words(Addr at) const;
    void store(Addr at, std::uint32_t value);
    void serve(Addr at, bool periodic, UsbLink* device, Pass& pass);
    void transact(std::array<std::uint32_t, 12>& head, bool periodic, UsbLink* device, Pass& pass);
    void buffer(std::array<std::uint32_t, 12>& head, std::uint8_t* data, std::uint32_t size, bool to_memory);

    unsigned cost(std::size_t data) const { return bytes_ ? kPacketBytes + static_cast<unsigned>(data) : 1; }

    Bus& memory_;
    UsbNode node_;
    bool bytes_ = false;
};

}  // namespace vitaemu
