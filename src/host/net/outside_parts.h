// The inside of outside.cpp, for its tests. The program uses make_outside() and nothing from here:
// what these open is not held to any rule about addresses.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "host/net/outside.h"

namespace vitaemu::net {

// Outside::refusal for a PC with these addresses.
std::string refusal_of(std::uint32_t address, std::span<const std::uint32_t> own, bool lan);
// Whether a datagram may go. The name server's own port is reached whatever its address is.
bool may_send(std::uint32_t to, std::uint16_t port, std::uint32_t name_server, bool refused);

// Sockets to any address, loopback too: what the tests use to try them over loopback.
std::unique_ptr<Outside::Stream> open_stream(std::uint32_t address, std::uint16_t port);
std::unique_ptr<Outside::Datagrams> open_datagrams();

}  // namespace vitaemu::net
