// A DSI transmitter: the generator of a picture's timing, its interrupts, and the queue of
// programs. What the programs send is not modelled: the panel gets its picture from the
// IFTU's side. docs/hardware/display.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/display/picture.h"
#include "hw/display/pixel_clock.h"

namespace vitaemu {

class Dsi : public Device {  // 0xE5050000 (the panel), 0xE5060000 (HDMI); size 0x1000
public:
    // `clock`: one count of a line. 0 when nothing is connected: it cannot be started.
    Dsi(unsigned head, Picoseconds clock, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now);
    ~Dsi() override;
    Dsi(const Dsi&) = delete;
    Dsi& operator=(const Dsi&) = delete;
    Dsi(Dsi&&) = delete;
    Dsi& operator=(Dsi&&) = delete;

    std::function<CountTime()> count_clock;  // in place of `clock`, asked at each start
    std::function<void(bool)> on_interrupt;
    std::function<void(Lines)> on_fetch;  // the line at which the next picture is fetched, or the next field
    std::function<void()> on_alarm_set;   // an access has made something due

    bool running() const { return running_; }
    bool scanning() const;  // between a fetch and the last line that shows

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t& at(Addr offset) { return regs_[offset / 4]; }
    std::uint32_t at(Addr offset) const { return regs_[offset / 4]; }
    std::uint64_t place(std::uint32_t position) const;  // counts from the start of a picture
    std::uint64_t count() const;
    bool fields() const { return at(0x004) & 1; }  // two to a picture
    std::uint32_t rows() const;                    // the lines of a picture
    Picoseconds span(std::uint64_t counts) const { return counts * clock_.over / clock_.under; }
    void arrange();
    void due();
    void start();
    void stop_running();
    void line();
    void unknown(const std::string& what);

    const std::string name_;
    CountTime clock_;
    Diagnostics& diag_;
    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;

    std::array<std::uint32_t, 0x400> regs_{};
    std::vector<std::uint32_t> program_, commands_;
    std::uint32_t status_ = 0, link_ = 0;  // interrupts of the timing; of the link
    bool running_ = false, level_ = false;
    Picoseconds began_ = 0;    // this picture
    std::uint32_t lines_ = 0;  // of it
    std::uint64_t next_ = 0;   // the place the event below stands for
    std::uint64_t event_ = 0;
};

}  // namespace vitaemu
