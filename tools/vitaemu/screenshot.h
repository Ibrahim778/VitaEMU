// The window's screenshots. No window is needed for it.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>

#include "common/io.h"
#include "common/png.h"

// Writes the picture, red in the low byte, as a new PNG file into the folder VitaEMU of `pictures`, and gives its
// name: the time, with thousandths, so that no other has it. Throws if that cannot be done.
inline std::filesystem::path keep_screenshot(const std::filesystem::path& pictures, unsigned width, unsigned height,
                                             std::span<const std::uint32_t> pixels) {
    if (pixels.empty())
        throw std::runtime_error("there is no picture yet");
    const vitaemu::Bytes png = vitaemu::png_file(width, height, pixels);
    const auto now = std::chrono::system_clock::now();
    const std::time_t second = std::chrono::system_clock::to_time_t(now);
    std::tm at{};
#ifdef _WIN32
    localtime_s(&at, &second);
#else
    localtime_r(&second, &at);
#endif
    char day[32];
    char name[48];
    std::strftime(day, sizeof day, "%Y-%m-%d %H.%M.%S", &at);
    const auto part = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::snprintf(name, sizeof name, "%s.%03d", day, static_cast<int>(part));
    const std::filesystem::path folder = pictures / "VitaEMU";
    std::filesystem::create_directories(folder);
    std::filesystem::path file = folder / (std::string(name) + ".png");
    for (int n = 2; std::filesystem::exists(file); n++)
        file = folder / (std::string(name) + " (" + std::to_string(n) + ").png");
    vitaemu::write_file(file, png);
    return file;
}
