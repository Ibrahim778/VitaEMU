// A DualShock 3 at the end of a USB cable: a full speed HID device with an interrupt endpoint each way. Its descriptors
// and reports are as Linux's hid-sony and the PS3 developer wiki have them. docs/hardware/usb.md.
#pragma once

#include <array>
#include <cstdint>

#include "core/diagnostics.h"
#include "hw/board/controls.h"
#include "hw/usb/usb_link.h"

namespace vitaemu {

class DualShock3 : public UsbLink {
public:
    explicit DualShock3(Diagnostics& diag) : diag_(diag) {}
    // The buttons that it has, and the sticks.
    void set_controls(const Controls& controls);

    bool pulled_up() const override { return true; }
    Speed speed() const override { return Speed::Full; }
    void begin_bus_reset() override;
    void end_bus_reset() override {}
    bool wants_frames() const override { return reports_; }
    void start_of_frame(unsigned number) override;
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

private:
    Bytes report() const;
    Bytes feature(unsigned number) const;  // empty: it has none of this number
    bool take_report(unsigned type, unsigned number, ByteSpan data);
    Answer refuse(const std::string& why);

    Diagnostics& diag_;
    std::uint32_t buttons_ = 0;
    std::array<std::uint8_t, 4> sticks_{0x80, 0x80, 0x80, 0x80};
    std::array<std::uint8_t, 6> host_{};  // the Bluetooth address that it shall call
    std::uint8_t page_ = 0;               // which of the pages report 0xEF gives
    unsigned configuration_ = 0;
    bool reports_ = false;  // it was told to send them
    bool due_ = false;
    unsigned frames_ = 0;
    Bytes data_;                // of the control transfer under way, either way
    std::size_t expected_ = 0;  // bytes that the host still sends
    unsigned report_type_ = 0, report_number_ = 0;
    enum class Stage { None, Reply, Taking, Done } stage_ = Stage::None;
};

}  // namespace vitaemu
