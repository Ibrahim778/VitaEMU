// The time of a file as the system's time, and back. One of the two ways is missing in each of
// the C++ libraries: MSVC's file_clock has no to_sys, and libc++ has no clock_cast.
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

template <typename Duration>
std::filesystem::file_time_type file_time(std::chrono::sys_time<Duration> time) {
    using To = std::filesystem::file_time_type::duration;
#ifdef _MSC_VER
    return std::chrono::time_point_cast<To>(std::chrono::clock_cast<std::chrono::file_clock>(time));
#else
    return std::chrono::time_point_cast<To>(std::chrono::file_clock::from_sys(time));
#endif
}

}  // namespace vitaemu
