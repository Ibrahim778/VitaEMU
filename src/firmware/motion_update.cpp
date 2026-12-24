#include "firmware/motion_update.h"

#include <stdexcept>

namespace vitaemu {

MotionProgram parse_motion_program(ByteSpan) { throw std::logic_error("motion_update: not built yet"); }
std::optional<Bytes> find_motion_package(ByteSpan, const KeyStore&, unsigned) { return std::nullopt; }
Bytes motion_flash_image(const MotionProgram&, unsigned, ByteSpan) { return {}; }

}  // namespace vitaemu
