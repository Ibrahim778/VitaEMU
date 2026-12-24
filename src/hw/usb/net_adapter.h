// A USB network adapter, whichever chip is in it: what the console's connector and the
// network see of it. The host sees the rest, a UsbLink.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>

#include "core/diagnostics.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class NetAdapter : public UsbLink {
public:
    using Mac = std::array<std::uint8_t, 6>;
    // The two the 3.65 firmware for kits has drivers for: SMSC's LAN9500 and Realtek's RTL8152.
    enum class Kind { Smsc, Realtek };

    virtual void set_powered(bool on) = 0;  // by the console's connector; off forgets all but the hardware address
    virtual void set_cable(bool in) = 0;    // the network's: the PHY's link
    std::function<void(ByteSpan frame)> on_send;  // to the wire, without its check sequence
    virtual void receive(ByteSpan frame) = 0;     // from the wire, the same
    virtual std::uint64_t dropped() const = 0;    // received frames the full queue has lost
};

// `mac`: the hardware address the adapter was made with.
std::unique_ptr<NetAdapter> make_net_adapter(NetAdapter::Kind kind, const NetAdapter::Mac& mac, Diagnostics& diag);

// What both chips do alike.
constexpr std::size_t kShortestFrame = 60, kLongestFrame = 1518;  // without check sequence; the longest with a VLAN tag
std::uint32_t ethernet_crc(ByteSpan data);  // CRC-32, bits taken low first, without the final inversion
bool to_everyone(ByteSpan frame);           // its destination is the broadcast address
unsigned multicast_index(ByteSpan destination);  // 0 to 63: the top six bits of the CRC as it goes on the wire
Bytes usb_string(const char* text);         // a string descriptor

}  // namespace vitaemu
