// The time of a file as the system's clock has it, and back. The standard's clock_cast does both,
// but libc++ (macOS) lacks it.
#pragma once

#include <chrono>
#include <filesystem>

namespace vitaemu {

inline auto system_time(std::filesystem::file_time_type time) {
#ifdef _MSC_VER
    return std::chrono::clock_cast<std::chrono::system_clock>(time);
#else
    return std::chrono::file_clock::to_sys(time);
#endif
}

template <class Duration>
auto file_time(std::chrono::sys_time<Duration> time) {
#ifdef _MSC_VER
    return std::chrono::clock_cast<std::chrono::file_clock>(time);
#else
    return std::chrono::file_clock::from_sys(time);
#endif
}

}  // namespace vitaemu
