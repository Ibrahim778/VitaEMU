// A Realtek RTL8152, a USB 2.0 Ethernet adapter: its descriptors, its two register spaces
// behind one vendor request, and its two bulk pipes. docs/hardware/network.md.
#pragma once

#include <cstdint>
#include <memory>

#include "hw/usb/net_adapter.h"

namespace vitaemu {

class Rtl8152 : public NetAdapter {
public:
    Rtl8152(const Mac& mac, Diagnostics& diag);  // `mac`: in its one-time memory
    ~Rtl8152() override;

    void set_powered(bool on) override;
    void set_cable(bool in) override;
    void receive(ByteSpan frame) override;
    std::uint64_t dropped() const override;

    bool pulled_up() const override;
    void begin_bus_reset() override;
    void end_bus_reset() override;
    bool fall_back() override;
    bool wants_frames() const override { return false; }
    void start_of_frame(unsigned /*number*/) override {}
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

protected:
    void have_agreed() override;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu
