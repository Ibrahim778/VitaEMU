// Names that are not looked up for the console. docs/superpowers/specs/2026-12-24-network-design.md, 5.3.
#pragma once

#include <string>

namespace vitaemu::net {

// PlayStation Network, its sign-in, shop, activation and updates: nothing here answers for them, and nothing goes
// there.
bool name_refused(const std::string& name);

}  // namespace vitaemu::net
