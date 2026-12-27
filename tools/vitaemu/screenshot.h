// The window's screenshots. No window is needed for it.
#pragma once

#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <format>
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
    const auto part = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    const std::string name = std::format("{:04}-{:02}-{:02} {:02}.{:02}.{:02}.{:03}", at.tm_year + 1900, at.tm_mon + 1,
                                         at.tm_mday, at.tm_hour, at.tm_min, at.tm_sec, part);
    const std::filesystem::path folder = pictures / "VitaEMU";
    std::filesystem::create_directories(folder);
    std::filesystem::path file = folder / (name + ".png");
    for (int n = 2; std::filesystem::exists(file); n++)
        file = folder / std::format("{} ({}).png", name, n);
    vitaemu::write_file(file, png);
    return file;
}
