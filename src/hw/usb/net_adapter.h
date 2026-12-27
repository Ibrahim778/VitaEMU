// A USB network adapter, whichever chip is in it: what the console's connector and the
// network see of it. The host sees the rest, a UsbLink.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/diagnostics.h"
#include "core/scheduler.h"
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

    // Before anything else: the two ends of the cable take time to agree on how they talk. Without this they have
    // agreed at once. For a chip that a processor drives in the middle of its turn, `now` is that processor's time,
    // and `on_alarm_set` is told that something is due soon.
    void take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<void()> on_alarm_set);
    NetAdapter() = default;
    ~NetAdapter() override;
    NetAdapter(const NetAdapter&) = delete;
    NetAdapter& operator=(const NetAdapter&) = delete;
    NetAdapter(NetAdapter&&) = delete;
    NetAdapter& operator=(NetAdapter&&) = delete;

protected:
    // IEEE 802.3, clause 28. `anew`: the chip falls silent so that the other end begins again too; else the other end
    // has just come.
    void negotiate(bool anew);
    void stop_negotiating();  // it is off, or the cable is out
    bool agreed() const { return !negotiation_; }
    virtual void have_agreed() = 0;  // some time after negotiate, if there is time

private:
    Scheduler* scheduler_ = nullptr;
    std::function<Picoseconds()> now_;
    std::function<void()> on_alarm_set_;
    std::uint64_t negotiation_ = 0;  // the event of its end
};

// `mac`: the hardware address the adapter was made with.
std::unique_ptr<NetAdapter> make_net_adapter(NetAdapter::Kind kind, const NetAdapter::Mac& mac, Diagnostics& diag);

// What both chips do alike.
constexpr std::size_t kShortestFrame = 60, kLongestFrame = 1518;  // without check sequence; the longest with a VLAN tag
std::uint32_t ethernet_crc(ByteSpan data);       // CRC-32, bits taken low first, without the final inversion
bool to_everyone(ByteSpan frame);                // its destination is the broadcast address
unsigned multicast_index(ByteSpan destination);  // 0 to 63: the top six bits of the CRC as it goes on the wire
std::string hexed(std::uint32_t value);          // "0xC84"
Bytes usb_string(std::string_view text);         // a string descriptor

}  // namespace vitaemu
