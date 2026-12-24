#include "host/net/net_record.h"

#include <stdexcept>

namespace vitaemu {

std::unique_ptr<NetLink> make_net_recorder(std::unique_ptr<NetLink>, const std::filesystem::path&) { throw std::runtime_error("no recording yet"); }

std::unique_ptr<NetLink> make_net_replay(const std::filesystem::path&, std::function<void(const std::string&)>, std::function<void(const std::string&)>) {
    throw std::runtime_error("no playing back yet");
}

}  // namespace vitaemu
