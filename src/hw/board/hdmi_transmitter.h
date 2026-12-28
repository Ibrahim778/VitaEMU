// The HDMI transmitter: an Analog Devices ADV7533 (Sony calls it AD80244), which takes the
// picture of DSI head 1. It is on I2C bus 1 with four addresses and has one interrupt line.
// docs/hardware/hdmi.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/board/hdmi_monitor.h"
#include "hw/soc/i2c.h"

namespace vitaemu {

// What becomes of the colours between DSI and the monitor's screen.
struct HdmiColours {
    std::array<std::uint8_t, 24> converter{};
    bool limited = false;                              // black is 16 and white 235 on the cable
    std::uint32_t sent(std::uint32_t pixel) const;     // a pixel of DSI's as it goes down the cable
    void show(std::span<std::uint32_t> pixels) const;  // a whole picture, to what the screen has
};

class HdmiTransmitter {
public:
    static constexpr unsigned kMain = 0x3D, kPackets = 0x38, kEdid = 0x3F, kCec = 0x3E;  // on the bus, 7 bits

    HdmiTransmitter(Diagnostics& diag, Scheduler& scheduler) : diag_(diag), scheduler_(scheduler) { power_on(); }
    ~HdmiTransmitter();
    HdmiTransmitter(const HdmiTransmitter&) = delete;
    HdmiTransmitter& operator=(const HdmiTransmitter&) = delete;
    HdmiTransmitter(HdmiTransmitter&&) = delete;
    HdmiTransmitter& operator=(HdmiTransmitter&&) = delete;

    void attach(I2c& bus);                   // which it outlives, or is not used after
    std::function<void(bool)> on_interrupt;  // it asks, or does no longer
    std::function<void()> on_alarm_set;      // an access has made something due
    std::function<bool()> stream;            // is there a picture on DSI
    // Says that the monitor has HDCP and took it. There is no key and nothing is encrypted: only the answer is made up.
    bool pretends_hdcp = false;

    void plug(const Edid& monitor);
    void unplug();
    // Why the monitor is dark; null: it shows what comes over DSI.
    const char* dark() const;
    // Is black 16 and white 235 in what it sends, by its own packet about the picture?
    bool limited() const;
    // A pixel of DSI's as it goes down the cable, after the chip's colour converter.
    std::uint32_t sent(std::uint32_t pixel) const { return colours().sent(pixel); }
    HdmiColours colours() const;

private:
    struct Port;
    using Map = std::array<std::uint8_t, 256>;

    void power_on();
    std::uint8_t read(unsigned map, std::uint8_t at);
    void write(unsigned map, std::uint8_t at, std::uint8_t value);
    void write_main(std::uint8_t at, std::uint8_t value);
    void write_cec(std::uint8_t at, std::uint8_t value);
    void send_message();
    void unknown(unsigned map, std::uint8_t at, const char* what, int value = -1);
    bool powered() const { return !(main_[0x41] & 0x40); }
    bool locked() const { return powered() && stream && stream(); }
    void sense();  // power or plug has changed
    void read_edid();
    void authenticate();
    void forget_hdcp();
    void later(std::uint64_t& event, Picoseconds delay, std::function<void()> what);
    void forget(std::uint64_t& event);
    void raise(std::uint8_t at, std::uint8_t bits);
    void line();

    Diagnostics& diag_;
    Scheduler& scheduler_;
    Map main_{}, cec_{}, packets_{}, edid_{};
    std::optional<Edid> monitor_;
    bool sensed_ = false, level_ = false;
    std::uint64_t sensing_ = 0, reading_ = 0, authenticating_ = 0, sending_ = 0;  // events under way
};

}  // namespace vitaemu
