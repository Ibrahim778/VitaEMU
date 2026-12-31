#include "hw/devkit/deci4p.h"

namespace vitaemu::deci4p {

std::optional<Bytes> take_packet(Bytes& buffer) {
    if (buffer.size() < 4)
        return std::nullopt;
    const std::size_t size = size_of(buffer);
    if (buffer[3] != kVersion || size < kHeader || size > kLargest)
        throw FormatError("not a DECI4P packet");
    if (buffer.size() < size)
        return std::nullopt;
    Bytes packet(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size));
    buffer.erase(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size));
    return packet;
}

std::optional<Notice> notice(ByteSpan p) {
    if (p.size() < 40 || protocol(p) != kDcmp || p[16] != 2 || p[17] != 1)
        return std::nullopt;
    return Notice{rd32(p, 20), (p[36] & 1) != 0, (p[36] & 2) != 0};
}

Bytes start_order(std::uint32_t which) {
    Bytes p = packet(24, 0x4000, kNodeKit, kDcmp);
    p[17] = 4;
    wr32(p, 20, which);
    return p;
}

std::optional<Bytes> Starter::packet(ByteSpan p) {
    if (protocol(p) == kDcmp && p.size() >= 22 && p[16] == 2 && p[17] == 4 && p[20] == 0xF && p[21] == 1)
        seen_ = started_ = false;  // the kit starts
    const std::optional<Notice> n = notice(p);
    if (!n || n->protocol != protocol_)
        return std::nullopt;
    started_ = n->there && (n->started || seen_);
    seen_ = n->there;
    if (!n->there || n->started)
        return std::nullopt;
    return start_order(protocol_);
}

}  // namespace vitaemu::deci4p
