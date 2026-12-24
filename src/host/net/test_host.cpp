#include "host/net/test_host.h"

namespace vitaemu::net {

std::unique_ptr<Outside::Stream> open_test_host(std::uint16_t) { return {}; }

}  // namespace vitaemu::net
