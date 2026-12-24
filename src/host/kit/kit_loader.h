// The PC's words to a development kit's program loader (LOADP), and what it answers.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu {

// Starts host0:<...> as an application whose app0: is `app0`, a folder of host0: as well.
// std::invalid_argument for a name or arguments that no packet can hold.
Bytes start_program(const std::string& path, const std::vector<std::string>& arguments, const std::string& app0);
Bytes end_program(std::uint32_t process);

struct LoaderNews {
    enum class Kind { Started, NotStarted, Ended, Killed, NotKilled } kind;
    std::uint32_t process = 0;
    std::uint32_t value = 0;  // NotStarted, NotKilled: the kit's error. Ended: the program's result
};
// None: another packet, or news nobody here waits for.
std::optional<LoaderNews> loader_news(ByteSpan packet);
std::string loader_error(std::uint32_t error);  // in words, with its number

}  // namespace vitaemu
