// What a part of the router (TCP, UDP to the outside) has of the rest of it.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "common/bytes.h"
#include "core/scheduler.h"

namespace vitaemu::net {

struct RouterPart {
    std::function<Picoseconds()> now;
    // A packet to the console, a fixed time from now, in fragments if it is long. After one that was sent before it.
    std::function<void(std::uint8_t protocol, std::uint32_t from, std::uint32_t to, ByteSpan payload)> send;
    std::function<void(const std::string& kind)> drop;  // counted, and said once for each kind
    std::function<void(const std::string& line)> log;
};

// Between two moments at which the router looks at its parts and they at their sockets and timers. They
// come all the while the cable is in, whether anything is open or not, so a replay can have the same.
constexpr Picoseconds kRouterTick = 1'000'000'000;  // 1 ms (docs/STANDINS.md)

}  // namespace vitaemu::net
