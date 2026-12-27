// A run's network traffic kept in a file, and played back. docs/superpowers/specs/2026-12-24-network-design.md, 6.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "hw/usb/net_link.h"

namespace vitaemu {

// `inside`, with every frame of both ways written to `file` with its moment. The file is made at once
// (std::runtime_error if it cannot be) and is whole up to the last frame whenever the run ends.
std::unique_ptr<NetLink> make_net_recorder(std::unique_ptr<NetLink> inside, const std::filesystem::path& file);

// The network of such a file: the frames for the console come at their recorded moments, and what the console sends is
// compared. At the first difference `stop` is called once with what differs (never with the contents), and nothing
// more is played. std::runtime_error if the file is not one of ours or is cut off.
std::unique_ptr<NetLink> make_net_replay(const std::filesystem::path& file,
                                         std::function<void(const std::string& why)> stop,
                                         std::function<void(const std::string& line)> trace = {});

}  // namespace vitaemu
