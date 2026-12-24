#include "hw/usb/net_adapter.h"

#include <algorithm>

#include "hw/usb/lan9500.h"
#include "hw/usb/rtl8152.h"

namespace vitaemu {

std::unique_ptr<NetAdapter> make_net_adapter(NetAdapter::Kind kind, const NetAdapter::Mac& mac, Diagnostics& diag) {
    if (kind == NetAdapter::Kind::Realtek)
        return std::make_unique<Rtl8152>(mac, diag);
    return std::make_unique<Lan9500>(mac, diag);
}

std::uint32_t ethernet_crc(ByteSpan data) {
    std::uint32_t crc = ~0u;
    for (const std::uint8_t byte : data) {
        crc ^= byte;
        for (int bit = 0; bit < 8; bit++)
            crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    return crc;
}

bool to_everyone(ByteSpan frame) {
    return std::all_of(frame.begin(), frame.begin() + 6, [](std::uint8_t b) { return b == 0xFF; });
}

// The top six bits on the wire are the low six of ours, reversed.
unsigned multicast_index(ByteSpan destination) {
    const std::uint32_t crc = ethernet_crc(destination);
    unsigned index = 0;
    for (int bit = 0; bit < 6; bit++)
        index |= (crc >> bit & 1) << (5 - bit);
    return index;
}

Bytes usb_string(const char* text) {
    Bytes out{0, 3};
    for (; *text; text++)
        out.insert(out.end(), {static_cast<std::uint8_t>(*text), 0});
    out[0] = static_cast<std::uint8_t>(out.size());
    return out;
}

}  // namespace vitaemu
