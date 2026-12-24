// The router's TCP: the console's connections end here and are opened again outside.
#pragma once

#include <functional>
#include <memory>

#include "host/net/outside.h"
#include "host/net/packets.h"
#include "host/net/router_part.h"

namespace vitaemu::net {

class RouterTcp {
public:
    // Opens the other half of a connection. An empty pointer: refused, the console gets a reset.
    using Open = std::function<std::unique_ptr<Outside::Stream>(std::uint32_t address, std::uint16_t port)>;
    RouterTcp(RouterPart part, Open open);
    ~RouterTcp();

    // A whole IPv4 packet with a TCP segment, for any address but the console's own.
    void packet(const Ipv4& ip);

    void tick();
    bool busy() const;
    void close_all();  // the cable is out

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu::net
