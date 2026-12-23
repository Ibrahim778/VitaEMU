// The OLED panel's command side: on SPI controller 2, nine bits at a time, the first of
// them 0 for a command and 1 for a parameter. Its picture comes over DSI, not here.
// docs/hardware/display.md.
#pragma once

#include <cstdint>

#include "core/diagnostics.h"
#include "hw/soc/spi_master.h"

namespace vitaemu {

class OledPanel : public SpiDevice {
public:
    explicit OledPanel(Diagnostics& diag) : diag_(diag) {}

    void begin() override;
    std::uint32_t exchange(std::uint32_t word) override;
    void power(bool on);  // its reset line; off forgets everything

    bool awake() const { return awake_; }
    bool shown() const { return shown_; }  // told to show what comes over DSI

private:
    void unit(std::uint32_t bits);
    void command(std::uint8_t code);
    std::uint8_t answer(std::uint8_t code, unsigned at) const;

    Diagnostics& diag_;
    bool powered_ = false, awake_ = false, shown_ = false;
    std::uint32_t in_ = 0, out_ = 0;  // the units that are under way
    unsigned bits_ = 0;               // of them
    unsigned units_ = 0;              // parameters since the last command
    bool answering_ = false;
    std::uint8_t code_ = 0;
};

}  // namespace vitaemu
