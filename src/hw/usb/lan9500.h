// An SMSC LAN9500, a USB 2.0 Ethernet adapter: its descriptors, its registers behind vendor
// requests, and its two bulk pipes. docs/superpowers/specs/2026-12-24-network-design.md, 3.3
// and 3.4.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>

#include "core/diagnostics.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class Lan9500 : public UsbLink {
public:
    using Mac = std::array<std::uint8_t, 6>;
    Lan9500(const Mac& mac, Diagnostics& diag);  // `mac`: in its EEPROM
    ~Lan9500() override;

    void set_powered(bool on);  // by the console's connector; off forgets everything but the EEPROM
    void set_cable(bool in);    // the network's: the PHY's link
    std::function<void(ByteSpan frame)> on_send;  // to the wire, without its check sequence
    void receive(ByteSpan frame);                 // from the wire, the same
    std::uint64_t dropped() const;                // received frames the full queue has lost

    bool pulled_up() const override;
    void begin_bus_reset() override;
    void end_bus_reset() override;
    bool fall_back() override;
    bool wants_frames() const override { return false; }
    void start_of_frame(unsigned) override {}
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu
