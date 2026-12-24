// The only code that opens sockets to anywhere but this PC. host/net/net_socket stays with loopback on purpose.
#include "host/net/outside.h"

#include <stdexcept>

namespace vitaemu {

std::unique_ptr<Outside> make_outside(bool) { throw std::runtime_error("no way to the outside yet"); }

}  // namespace vitaemu
