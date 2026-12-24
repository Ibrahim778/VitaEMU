#include "host/net/router_tcp.h"

namespace vitaemu::net {

struct RouterTcp::State {
    RouterPart part;
    Open open;
};

RouterTcp::RouterTcp(RouterPart part, Open open) : s_(new State{std::move(part), std::move(open)}) {}
RouterTcp::~RouterTcp() = default;
void RouterTcp::packet(const Ipv4&) { s_->part.drop("TCP"); }
void RouterTcp::tick() {}
bool RouterTcp::busy() const { return false; }
void RouterTcp::close_all() {}

}  // namespace vitaemu::net
