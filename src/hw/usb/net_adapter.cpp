#include "hw/usb/net_adapter.h"

#include <algorithm>
#include <format>
#include <utility>

#include "hw/usb/lan9500.h"
#include "hw/usb/rtl8152.h"

namespace vitaemu {

namespace {
constexpr Picoseconds kMillisecond = 1'000'000'000;
// The shortest silence of the standard, 1200 to 1500 ms (break_link_timer). Then three bursts of pulses that are alike
// and three that say the same was heard here; they may come 5.7 to 22.3 ms after each other.
constexpr Picoseconds kSilence = 1200 * kMillisecond, kBursts = 6 * 14 * kMillisecond;
}  // namespace

NetAdapter::~NetAdapter() { stop_negotiating(); }

void NetAdapter::take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<void()> on_alarm_set) {
    scheduler_ = &scheduler;
    now_ = std::move(now);
    on_alarm_set_ = std::move(on_alarm_set);
}

void NetAdapter::stop_negotiating() {
    if (negotiation_)
        scheduler_->cancel(negotiation_);
    negotiation_ = 0;
}

void NetAdapter::negotiate(bool anew) {
    if (!scheduler_)
        return;
    stop_negotiating();
    const Picoseconds clock = scheduler_->now();
    negotiation_ = scheduler_->schedule(std::max(now_(), clock) - clock + (anew ? kSilence : 0) + kBursts, [this] {
        negotiation_ = 0;
        have_agreed();
    });
    on_alarm_set_();
}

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

std::string hexed(std::uint32_t value) { return std::format("0x{:X}", value); }

Bytes usb_string(std::string_view text) {
    Bytes out{0, 3};
    for (const char c : text)
        out.insert(out.end(), {static_cast<std::uint8_t>(c), 0});
    out[0] = static_cast<std::uint8_t>(out.size());
    return out;
}

}  // namespace vitaemu
