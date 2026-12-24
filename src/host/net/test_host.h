// The host 10.86.0.80, test.vitaemu, which lives in this program: one plain page, the same in every run.
#pragma once

#include <cstdint>
#include <memory>

#include "host/net/outside.h"

namespace vitaemu::net {

// The host's end of a connection to `port`, or an empty pointer if nobody listens there (all but 80).
std::unique_ptr<Outside::Stream> open_test_host(std::uint16_t port);

}  // namespace vitaemu::net
