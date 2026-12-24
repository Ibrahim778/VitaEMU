#include "host/net/router_udp.h"

namespace vitaemu::net {

struct RouterUdp::State {
    RouterPart part;
    Outside& outside;
};

RouterUdp::RouterUdp(RouterPart part, Outside& outside) : s_(new State{std::move(part), outside}) {}
RouterUdp::~RouterUdp() = default;
void RouterUdp::packet(const Ipv4&, const Udp&) { s_->part.drop("UDP to outside the network"); }
void RouterUdp::question(std::uint32_t, const Udp&, const Dns&) { s_->part.drop("a question for a name outside"); }
void RouterUdp::tick() {}
bool RouterUdp::busy() const { return false; }
void RouterUdp::close_all() {}

}  // namespace vitaemu::net
