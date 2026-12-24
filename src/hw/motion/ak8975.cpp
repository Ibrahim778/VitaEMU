#include "hw/motion/ak8975.h"

#include <utility>

namespace vitaemu {

Ak8975::Ak8975(Scheduler& scheduler, std::function<Vec3()> raw_field, std::function<void(bool)> ready)
    : scheduler_(scheduler), raw_field_(std::move(raw_field)), ready_(std::move(ready)) {}
void Ak8975::set_power(bool) {}
bool Ak8975::start(std::uint8_t) { return false; }
bool Ak8975::write(std::uint8_t) { return false; }
std::uint8_t Ak8975::read() { return 0xFF; }
void Ak8975::stop() {}

}  // namespace vitaemu
