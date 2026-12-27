// The network behind the console's adapter: a router of our own with a small network, all of it
// inside this program. docs/superpowers/specs/2026-12-24-network-design.md, 5.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "host/net/outside.h"
#include "hw/usb/net_link.h"

namespace vitaemu {

class Router : public NetLink {
public:
    static constexpr std::uint32_t kGateway = 0x0A560001, kConsole = 0x0A560002, kTestHost = 0x0A560050;  // 10.86.0.x
    static constexpr std::array<std::uint8_t, 6> kGatewayMac = {0x02, 0x00, 0x0A,
                                                                0x56, 0x00, 0x01};  // locally administered
    static constexpr std::array<std::uint8_t, 6> kTestHostMac = {0x02, 0x00, 0x0A, 0x56, 0x00, 0x50};
    static constexpr Picoseconds kAnswerAfter = 200'000'000;  // 0.2 ms (docs/STANDINS.md)
    // `log`: a line for each kind of packet that is dropped, once, and for a lease. `trace`, if there
    // is one: a line for each frame, never with its contents. `outside`: the way out, or nothing but
    // the router and the test host.
    explicit Router(std::function<void(const std::string& line)> log,
                    std::function<void(const std::string& line)> trace = {}, std::unique_ptr<Outside> outside = {});
    ~Router() override;
    Router(const Router&) = delete;
    Router& operator=(const Router&) = delete;
    Router(Router&&) = delete;
    Router& operator=(Router&&) = delete;

    void attached(Scheduler& scheduler, Turn turn) override;
    void detached() override;
    void send(ByteSpan frame) override;

    // How many of each kind have been dropped, over the router's whole life.
    const std::map<std::string, std::uint64_t>& drops() const;

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu
