// The network behind the console's adapter: a router of our own with a small network, all of it
// inside this program. docs/superpowers/specs/2026-12-24-network-design.md, 5.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "hw/usb/net_link.h"

namespace vitaemu {

class Router : public NetLink {
public:
    static constexpr std::uint32_t kGateway = 0x0A560001, kConsole = 0x0A560002, kTestHost = 0x0A560050;  // 10.86.0.x
    static constexpr Picoseconds kAnswerAfter = 200'000'000;  // 0.2 ms (docs/STANDINS.md)
    // `log`: a line for each kind of packet that is dropped, once, and for a lease. `trace`, if there
    // is one: a line for each frame, never with its contents.
    explicit Router(std::function<void(const std::string& line)> log, std::function<void(const std::string& line)> trace = {});
    ~Router() override;

    void attached(Scheduler& scheduler, Turn turn) override;
    void detached() override;
    void send(ByteSpan frame) override;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu
