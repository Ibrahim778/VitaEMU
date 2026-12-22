// How a device tells the machine that something worth showing happened
// (a line of UART text, a progress code, the ARM being released).
#pragma once

#include <functional>
#include <string>

namespace vitaemu {

using EventSink = std::function<void(const std::string& kind, const std::string& text)>;

}  // namespace vitaemu
