#include "host/net/router.h"

namespace vitaemu {

struct Router::State {};

Router::Router(std::function<void(const std::string&)>, std::function<void(const std::string&)>) : s_(std::make_unique<State>()) {}
Router::~Router() = default;
void Router::attached(Scheduler&, Turn) {}
void Router::detached() {}
void Router::send(ByteSpan) {}

}  // namespace vitaemu
