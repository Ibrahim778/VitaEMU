// The motion chip's peripherals.
#include <functional>
#include <map>
#include <string>

#include "test_util.h"

using namespace vitaemu;

namespace {
}  // namespace

void register_motion_chip_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    static_cast<void>(tests);
#undef T
}
