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

}  // namespace vitaemu::deci4p
