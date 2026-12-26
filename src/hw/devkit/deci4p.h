// DECI4P, the packets between a development kit, its communication processor and the PC:
// a header of 16 bytes (size in 24 bits, version, source, destination, protocol, a zero
// word), then the protocol's own data. docs/hardware/debug-sdio.md.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/bytes.h"

namespace vitaemu::deci4p {

inline constexpr std::size_t kHeader = 16, kLargest = 0x11000;
inline constexpr std::uint8_t kVersion = 0x40;
inline constexpr std::uint16_t kNodeCp = 0x6000, kNodeKit = 0x8000;
inline constexpr std::uint32_t kDcmp = 0x100, kTsmp = 0x2000, kCpup = 0x3000;
inline constexpr std::uint32_t kKernelText = 0x90030080;  // and the three after: one for each core

inline std::size_t size_of(ByteSpan p) { return rd32(p, 0) & 0xFFFFFF; }
inline std::uint16_t source(ByteSpan p) { return rd16(p, 4); }
inline std::uint16_t destination(ByteSpan p) { return rd16(p, 6); }
inline std::uint32_t protocol(ByteSpan p) { return rd32(p, 8); }

// A packet of zeroes after its header, `size` bytes in all.
inline Bytes packet(std::size_t size, std::uint16_t from, std::uint16_t to, std::uint32_t protocol_number) {
    Bytes p(size);
    wr32(p, 0, static_cast<std::uint32_t>(size) | std::uint32_t{kVersion} << 24);
    wr32(p, 4, from | std::uint32_t{to} << 16);
    wr32(p, 8, protocol_number);
    return p;
}

// Takes the first packet out of a stream that has arrived so far; none: more is to come.
// FormatError if what stands there is no packet's beginning.
std::optional<Bytes> take_packet(Bytes& buffer);

// DCMP's notice that the kit has a protocol. The PC must start some before they answer.
struct Notice {
    std::uint32_t protocol;
    bool there, started;
};
std::optional<Notice> notice(ByteSpan packet);  // none: another packet
Bytes start_order(std::uint32_t protocol);      // from the PC

// The PC's side of starting one of them. An order has no answer: the kit repeats its notices each
// time the connection comes up, so one that comes again was sent over a connection.
class Starter {
public:
    explicit Starter(std::uint32_t protocol) : protocol_(protocol) {}
    std::optional<Bytes> packet(ByteSpan from_kit);  // the order to send, if any
    bool started() const { return started_; }

private:
    std::uint32_t protocol_;
    bool seen_ = false, started_ = false;
};

}  // namespace vitaemu::deci4p
