// The router's UDP to the outside, and names asked of the PC's own name server.
#pragma once

#include <memory>

#include "host/net/outside.h"
#include "host/net/packets.h"
#include "host/net/router_part.h"

namespace vitaemu::net {

class RouterUdp {
public:
    RouterUdp(RouterPart part, Outside& outside);
    ~RouterUdp();

    // A datagram for an address outside the router's network. `ip` is whole.
    void packet(const Ipv4& ip, const Udp& datagram);
    // A question put to the gateway. The caller has seen that it can be read; the bytes go on as they came.
    // `from` and `datagram.from` are who gets the answer.
    void question(std::uint32_t from, const Udp& datagram, const Dns& dns);

    void tick();
    bool busy() const;
    void close_all();  // the cable is out

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu::net
