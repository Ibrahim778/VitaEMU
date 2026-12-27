#include "host/kit/kit_loader.h"

#include <cstdio>
#include <stdexcept>

#include "hw/devkit/deci4p.h"

namespace vitaemu {

namespace {
constexpr std::uint32_t kProtocol = 0x24000;
constexpr std::size_t kOrder = 17, kFront = 20;
constexpr std::uint8_t kStart = 0, kKill = 4, kNoticeEnded = 0x81, kNoticeKilled = 0x82;
constexpr std::size_t kLongestPath = 0x400, kMostArguments = 0x3F;
// Behind the arguments, for the application manager: its size, a list of files that stand in
// for others (none), and what app0: is.
constexpr std::size_t kLaunch = 0x814, kLaunchApp0 = 0x404, kApp0Size = 1040;

void append32(Bytes& out, std::uint32_t v) {
    out.resize(out.size() + 4);
    wr32(out, out.size() - 4, v);
}
void append_text(Bytes& out, const std::string& text) {
    append32(out, static_cast<std::uint32_t>(text.size() + 1));
    out.insert(out.end(), text.begin(), text.end());
    out.resize((out.size() + 4) & ~std::size_t{3});
}
Bytes whole(std::uint8_t order, const Bytes& body) {
    if (kFront + body.size() > deci4p::kLargest)
        throw std::invalid_argument("too many arguments");
    Bytes out = deci4p::packet(kFront + body.size(), 0x4000, deci4p::kNodeKit, kProtocol);
    out[kOrder] = order;
    std::copy(body.begin(), body.end(), out.begin() + kFront);
    return out;
}
}  // namespace

Bytes start_program(const std::string& path, const std::vector<std::string>& arguments, const std::string& app0) {
    if (path.size() >= kLongestPath || app0.size() >= kApp0Size)
        throw std::invalid_argument("the program's path is too long");
    if (arguments.size() > kMostArguments)
        throw std::invalid_argument("too many arguments");
    Bytes body;
    append32(body, 0);  // attributes
    append32(body, 0);
    append32(body, 0);  // priority and stack: as the program has them
    append32(body, 0);
    append32(body, static_cast<std::uint32_t>(arguments.size()));
    append_text(body, path);
    for (const std::string& argument : arguments)
        append_text(body, argument);
    const std::size_t launch = body.size();
    body.resize(launch + kLaunch);
    wr32(body, launch, static_cast<std::uint32_t>(kLaunch));
    std::copy(app0.begin(), app0.end(), body.begin() + static_cast<std::ptrdiff_t>(launch + kLaunchApp0));
    return whole(kStart, body);
}

Bytes end_program(std::uint32_t process) {
    Bytes body;
    append32(body, process);
    return whole(kKill, body);
}

std::optional<LoaderNews> loader_news(ByteSpan p) {
    if (p.size() < kFront + 4 || deci4p::protocol(p) != kProtocol)
        return std::nullopt;
    const auto word = [&](std::size_t at) { return p.size() >= at + 4 ? rd32(p, at) : 0; };
    using Kind = LoaderNews::Kind;
    switch (p[kOrder]) {
    case kStart + 1:
        return word(20) ? LoaderNews{Kind::NotStarted, 0, word(20)} : LoaderNews{Kind::Started, word(24), 0};
    case kKill + 1:
        if (word(20))
            return LoaderNews{Kind::NotKilled, 0, word(20)};
        return std::nullopt;  // the notice says it
    case kNoticeEnded: return LoaderNews{Kind::Ended, word(20), word(24)};
    case kNoticeKilled: return LoaderNews{Kind::Killed, word(20), 0};
    default: return std::nullopt;
    }
}

std::string loader_error(std::uint32_t error) {
    const char* words = "the kit says no";
    switch (error) {
    case 0x30002: words = "the kit did not understand the request"; break;
    case 0x30008: words = "the kit has not enough memory"; break;
    case 0x3000A: words = "there is no such program, or the kit does not start programs from there"; break;
    case 0x3000B: words = "the kit does not accept the program's signature"; break;
    case 0x3000C:
    case 0x30028: words = "this is not a program (a SELF)"; break;
    case 0x30012: words = "there is no such process"; break;
    case 0x30018: words = "the program needs a function that the kit does not have"; break;
    case 0x30019: words = "the kit is not activated: it starts no programs made for development"; break;
    case 0x30026: words = "the kit does not let the PC at this process"; break;
    case 0x30030: words = "the program is for a newer system"; break;
    case 0x30036: words = "the program's param.sfo is missing or wrong"; break;
    case 0x30083: words = "the kit does not do this in its present mode"; break;
    default: break;
    }
    char text[160];
    std::snprintf(text, sizeof text, "%s (0x%x)", words, static_cast<unsigned>(error));
    return text;
}

}  // namespace vitaemu
