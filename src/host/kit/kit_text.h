// The text that a development kit sends to the PC, made into lines that say who wrote them.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>

#include "common/bytes.h"

namespace vitaemu {

// The kit's notice that it speaks a protocol of text and has not started it: the packet that
// asks for it. Any other packet: none.
std::optional<Bytes> start_text(ByteSpan packet);

class KitText {
public:
    explicit KitText(std::function<void(const std::string& line)> line) : line_(std::move(line)) {}
    // Takes a DECI4P packet; what is not text is passed over. Control characters come out as
    // \xNN: a program must not command the terminal.
    void packet(ByteSpan packet);
    void flush();  // the lines that have not ended yet

private:
    void give(const std::string& who, std::string& text);
    std::function<void(const std::string&)> line_;
    std::map<std::string, std::string> open_;  // by who writes it
};

}  // namespace vitaemu
