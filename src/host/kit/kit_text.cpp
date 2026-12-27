#include "host/kit/kit_text.h"

#include <algorithm>
#include <cstdio>

#include "hw/devkit/deci4p.h"

namespace vitaemu {

namespace {
// Behind the packet's header: port, kind and a byte of zero, process, thread, tag, time,
// length.
constexpr std::size_t kPort = 16, kKind = 18, kProcess = 20, kLength = 40, kText = 44;
constexpr std::uint8_t kData = 0, kEnded = 2;
constexpr std::uint16_t kKernelPort = 0x8000;
constexpr std::uint32_t kTty = 0x80030000, kSecureText = 0x900300C0;
constexpr std::size_t kLongestLine = 4096;

bool is_text(std::uint32_t protocol) {
    return (protocol >= kTty && protocol < kTty + 8) ||
           (protocol >= deci4p::kKernelText && protocol < deci4p::kKernelText + 4) || protocol == kSecureText;
}
}  // namespace

std::optional<Bytes> start_text(ByteSpan p) {
    const std::optional<deci4p::Notice> notice = deci4p::notice(p);
    if (!notice || !is_text(notice->protocol) || !notice->there || notice->started)
        return std::nullopt;
    return deci4p::start_order(notice->protocol);
}

void KitText::give(const std::string& who, std::string& text) {
    line_("[" + who + "] " + text);
    text.clear();
}

void KitText::flush() {
    for (auto& [who, text] : open_) {
        if (!text.empty())
            give(who, text);
    }
}

void KitText::packet(ByteSpan p) {
    if (p.size() < kText)
        return;
    const std::uint32_t protocol = deci4p::protocol(p);
    std::string who;
    bool process = false;
    if (protocol >= deci4p::kKernelText && protocol < deci4p::kKernelText + 4) {
        who = "kernel " + std::to_string(protocol - deci4p::kKernelText);
    } else if (protocol == kSecureText) {
        who = "secure";
    } else if (protocol >= kTty && protocol < kTty + 8) {
        process = rd16(p, kPort) != kKernelPort;
        char name[32] = "kernel";
        if (process)
            std::snprintf(name, sizeof name, "process %x", static_cast<unsigned>(rd32(p, kProcess)));
        who = name;
    } else {
        return;
    }
    if (process && p[kKind] == kEnded) {
        for (auto& [writer, text] : open_) {
            if (!text.empty() && (writer == who || writer.starts_with(who + " ")))
                give(writer, text);
        }
        line_("[" + who + "] has ended");
        return;
    }
    if (p[kKind] != kData)
        return;
    if (protocol > kTty && protocol < kTty + 8)
        who += " tty" + std::to_string(protocol - kTty);
    std::string& line = open_[who];
    const std::size_t length = std::min<std::size_t>(rd32(p, kLength), p.size() - kText);
    for (std::uint8_t c : p.subspan(kText, length)) {
        if (c == '\n') {
            give(who, line);
            continue;
        }
        if (c == '\r')
            continue;
        if ((c < 0x20 && c != '\t') || c == 0x7F) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\x%02X", c);
            line += escaped;
        } else {
            line += static_cast<char>(c);
        }
        if (line.size() >= kLongestLine)
            give(who, line);
    }
}

}  // namespace vitaemu
