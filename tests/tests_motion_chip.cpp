// The motion chip's peripherals, worked by register writes as its program would.
#include <algorithm>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/motion/motion_board.h"
#include "hw/motion/stm32_dma.h"
#include "hw/motion/stm32_i2c.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Addr kRcc = 0x40021000, kFlashControl = 0x40022000, kIwdg = 0x40003000, kPwr = 0x40007000, kAfio = 0x40010000,
               kExti = 0x40010400, kGpioA = 0x40010800, kGpioB = 0x40010C00, kGpioC = 0x40011000, kAdc = 0x40012400,
               kTim = 0x40012C00, kSpi = 0x40003800, kI2c = 0x40005400, kUsart = 0x40013800, kDma = 0x40020000,
               kRam = 0x20000000;
constexpr Picoseconds kUs = 1'000'000, kMs = 1'000 * kUs;
constexpr Addr kCalibration = 0x0800F400;

Bytes image() {
    Bytes flash(MotionBoard::kFlashSize, 0xFF);
    put(flash, 0x200, hex("01000007"));  // loader 1, board 0, type 7
    return flash;
}

struct Chip {
    Diagnostics diag;
    MotionBoard board{image(), diag};
    Chip() {
        board.set_program_select(true);
        board.set_power(true);
        board.set_reset(false);
    }
    void w(Addr a, std::uint32_t v, unsigned size = 4) { CHECK(board.bus().write(a, size, v)); }
    std::uint32_t r(Addr a, unsigned size = 4) {
        std::uint32_t v = 0;
        CHECK(board.bus().read(a, size, v));
        return v;
    }
    void run(Picoseconds time) { board.scheduler().advance(time); }
    void fine() {
        if (diag.stopped())
            throw TestFailure(diag.report().kind + ": " + diag.report().detail);
    }
    // 24 MHz / 6 * 4, and the clocks the program switches on.
    void clocks() {
        w(kRcc + 0x00, r(kRcc) | 1u << 16);
        CHECK(r(kRcc) & 1u << 17);
        w(kRcc + 0x04, 1u << 16 | 1u << 17 | 2u << 18);
        w(kRcc + 0x2C, 5);
        w(kRcc + 0x00, r(kRcc) | 1u << 24);
        CHECK(r(kRcc) & 1u << 25);
        w(kRcc + 0x04, r(kRcc + 0x04) | 2);
        CHECK((r(kRcc + 0x04) & 0xC) == 8);
        w(kRcc + 0x14, 0x17);
        w(kRcc + 0x18, 1 | 0x3C | 1u << 9 | 1u << 10 | 1u << 11 | 1u << 14);
        w(kRcc + 0x1C, 7 | 1u << 14 | 1u << 21 | 1u << 23);
        fine();
    }
    void channel(unsigned n, Addr peripheral, Addr memory, unsigned count, std::uint32_t ccr) {
        const Addr base = kDma + 0x08 + 0x14 * (n - 1);
        w(base + 8, peripheral);
        w(base + 12, memory);
        w(base + 4, count);
        w(base, ccr);
        w(base, ccr | 1);
    }
    std::uint32_t left(unsigned n) { return r(kDma + 0x0C + 0x14 * (n - 1)); }
};

// Stopped by the access.
void stops(const std::function<void(Chip&)>& access) {
    Chip c;
    access(c);
    CHECK(c.diag.stopped());
}

void motion_chip_clocks() {
    Chip c;
    CHECK(c.r(kRcc) == 0x83);  // the internal oscillator
    CHECK(c.r(kRcc + 0x14) == 0x14);
    CHECK(c.r(kRcc + 0x24) == (1u << 26 | 1u << 27));  // power and pin reset
    c.w(kRcc + 0x24, 1u << 24);
    CHECK(c.r(kRcc + 0x24) == 0);
    c.clocks();
    CHECK((c.r(kRcc + 0x04) & 1u << 17) != 0);  // PREDIV1's lowest bit, set by 5
    c.w(kRcc + 0x08, 0x009F0000);
    c.w(kFlashControl, 0);
    c.fine();
    stops([](Chip& s) { s.w(kRcc + 0x04, 2); });  // the PLL is not on
    stops([](Chip& s) { s.w(kRcc + 0x00, 0x82); });
}

// With times of its own: what a program waits for comes later.
void motion_chip_own_times() {
    const auto after = [](Chip& c, Addr at, std::uint32_t bit,
                          Picoseconds time) {  // the bit turns after just this time
        const std::uint32_t before = c.r(at) & bit;
        c.run(time - 1);
        CHECK((c.r(at) & bit) == before);
        c.run(1);
        CHECK((c.r(at) & bit) != before);
    };
    Chip c;
    c.board.take_time();
    CHECK(c.r(kRcc) == 0x83);  // the internal oscillator runs since the reset
    c.w(kRcc, 0x83 | 1u << 16);
    after(c, kRcc, 1u << 17, 2 * kMs);
    c.w(kRcc + 0x04, 1u << 16 | 1u << 17 | 2u << 18);
    c.w(kRcc + 0x2C, 5);
    c.w(kRcc, c.r(kRcc) | 1u << 24);
    CHECK(c.r(kRcc) & 1u << 17);  // the crystal goes on meanwhile
    after(c, kRcc, 1u << 25, 200 * kUs);
    c.w(kRcc + 0x04, c.r(kRcc + 0x04) | 2);
    c.w(kRcc, c.r(kRcc) & ~1u);
    CHECK(!(c.r(kRcc) & 2));
    c.w(kRcc, c.r(kRcc) | 1);
    after(c, kRcc, 2, 2 * kUs);
    c.w(kRcc + 0x24, 1);
    after(c, kRcc + 0x24, 2, 85 * kUs);
    c.w(kRcc + 0x24, 0);
    CHECK(!(c.r(kRcc + 0x24) & 2));

    c.w(kRcc + 0x18, 1u << 9);
    c.w(kAdc + 8, 1);
    c.w(kAdc + 8, 1 | 8);
    CHECK(c.r(kAdc + 8) == 1);
    c.w(kAdc + 8, 1 | 4);
    CHECK(c.r(kAdc + 8) == 5);
    after(c, kAdc + 8, 4, 83 * (kUs / 8));  // 83 clocks of 8 MHz
    c.fine();

    // An oscillator that is switched off before it runs never does.
    Chip off;
    off.board.take_time();
    off.w(kRcc, 0x83 | 1u << 16);
    off.w(kRcc, 0x83);
    off.run(5 * kMs);
    CHECK(off.r(kRcc) == 0x83);
    stops([](Chip& s) {
        s.board.take_time();
        s.w(kRcc, 0x83 | 1u << 16);
        s.w(kRcc + 0x04, 1);  // not ready
    });
}

// The chip starts some time after its supply, and wakes some time after the edge.
void motion_chip_own_wakes() {
    Diagnostics diag;
    Bytes flash = image();
    for (std::size_t at = 0x3000; at < 0x3100; at += 4)
        put(flash, at, hex(at == 0x3000 ? "00500020" : "09300008"));
    put(flash, 0x3008, hex("FEE7"));  // B .
    MotionBoard board{flash, diag};
    board.take_time();
    board.set_program_select(true);
    board.set_power(true);
    board.set_reset(false);
    CHECK(board.run_until(2'499 * kUs) && board.instructions() == 0 && !board.idle());
    CHECK(board.run_until(2'600 * kUs) && board.instructions() > 100);
    board.set_reset(true);
    board.set_reset(false);
    const std::uint64_t before = board.instructions();
    CHECK(board.run_until(2'700 * kUs) && board.instructions() > before);  // the supply was there

    Chip c;
    c.board.take_time();
    c.w(kRcc + 0x18, 1);
    c.w(kAfio + 0x14, 1);
    c.w(kExti + 0x08, 1u << 12);
    c.w(kExti, 1u << 12);
    c.board.enter_stop();
    CHECK(c.board.idle());
    c.board.host().begin();
    c.board.host().end();  // the edge wakes it
    CHECK(!c.board.idle());
    c.run(3'600'000 - 1);
    CHECK(c.board.host().exchange(0) == 0xFF && !c.board.idle());
    c.board.host().end();  // another one changes nothing
    c.run(1);
    CHECK(c.board.irq_line(40) && !c.board.idle());
    c.board.enter_stop();  // with the interrupt still there it does not even begin
    CHECK(!c.board.idle());
    c.w(kExti + 0x14, 1u << 12);
    c.board.enter_stop();
    c.board.host().end();
    c.board.host().begin();
    c.board.host().end();
    c.board.set_reset(true);  // in the middle of it
    c.board.set_reset(false);
    c.run(kMs);
    CHECK(!c.board.idle());
    c.fine();
}

// Without its select line it is in its loader, and waits there. After a crash the console switches
// it on so, and gives it the line and a reset a moment later.
void motion_chip_loader() {
    Diagnostics diag;
    MotionBoard board{image(), diag};
    board.set_program_select(false);
    board.set_power(true);
    board.set_reset(false);
    CHECK(board.idle() && board.run_until(5 * kMs) && board.now() == 5 * kMs && board.instructions() == 0);
    board.set_program_select(true);  // looked at only as a reset ends
    CHECK(board.idle());
    board.set_reset(true);
    CHECK(board.idle());
    board.set_reset(false);
    CHECK(!board.idle() && !diag.stopped());
    board.set_reset(true);
    board.set_program_select(false);
    board.set_reset(false);
    CHECK(board.idle() && !diag.stopped());
    board.host().begin();
    CHECK(diag.stopped() && diag.report().kind == "motion chip");
}

void motion_chip_gates() {
    stops([](Chip& c) { c.w(kGpioA, 0x44444444); });
    stops([](Chip& c) { c.r(kI2c); });
    stops([](Chip& c) { c.w(kSpi, 0); });
    stops([](Chip& c) { c.w(kDma + 0x04, 0); });
    stops([](Chip& c) { c.w(kTim, 0); });
    Chip c;
    // The program gives PWR no clock, and the ports E to G are not on its package.
    c.w(kPwr, 1);
    CHECK(c.r(kPwr) == 0);
    c.w(0x40011800, 0x44444440);
    CHECK(c.r(0x40011800) == 0);
    c.fine();
    c.clocks();
    c.w(kPwr, 1);
    CHECK(c.r(kPwr) == 0);  // still off
    c.w(kRcc + 0x1C, c.r(kRcc + 0x1C) | 1u << 28);
    c.w(kPwr, 1);
    CHECK(c.r(kPwr) == 1);
    // A reset through RCC.
    c.w(kSpi + 0x04, 3);
    c.w(kRcc + 0x10, 1u << 14);
    c.w(kRcc + 0x10, 0);
    CHECK(c.r(kSpi + 0x04) == 0 && c.r(kSpi + 0x08) == 2);
    c.fine();
}

void motion_chip_unknown() {
    Chip c;
    c.clocks();
    std::uint32_t v = 0;
    for (const Addr a : {Addr{0x40000000}, kSpi + 0x14, kRcc + 0x28, kGpioA + 0x18, kExti + 0x04, kIwdg + 0x0C,
                         kDma + 0x18, kDma + 0x94, Addr{0x40020408}, kAdc + 0x14, kTim + 0x18, Addr{0x08000100},
                         Addr{0x08000204}, Addr{0x20005000}})
        CHECK(!c.board.bus().read(a, 4, v));
    CHECK(!c.board.bus().read(kRcc, 1, v));
    CHECK(c.r(0x08000200, 2) == 1 && c.r(0x08000202, 1) == 0 && c.r(0x08000203, 1) == 7);
    c.fine();
    stops([](Chip& s) {
        s.clocks();
        s.w(kSpi, 0x800);
    });  // 16 bits
    stops([](Chip& s) {
        s.clocks();
        s.w(kI2c, 0x801);
    });  // POS
    stops([](Chip& s) {
        s.clocks();
        s.w(kAdc + 8, 2);
    });  // continuous
    stops([](Chip& s) {
        s.clocks();
        s.w(kTim + 0x0C, 1);
    });  // an interrupt of TIM1
    stops([](Chip& s) {
        s.clocks();
        s.w(kAfio + 4, 1);
    });  // a remap
    stops([](Chip& s) {
        s.clocks();
        s.w(kUsart + 0x10, 0x2000);
    });
}

void motion_chip_gpio() {
    Chip c;
    c.clocks();
    std::vector<bool> seen;
    c.board.on_host_line([&](bool high) { seen.push_back(high); });
    CHECK(c.board.host_line());  // pulled up while nothing drives it
    // PC6 open drain, high before it is an output.
    c.w(kGpioC + 0x10, 1u << 6);
    c.w(kGpioC, 0x47444444);
    CHECK(c.board.host_line() && (c.r(kGpioC + 8) & 1u << 6));
    c.w(kGpioC + 0x14, 1u << 6);
    CHECK(!c.board.host_line() && !(c.r(kGpioC + 8) & 1u << 6));
    c.w(kGpioC + 0x10, 1u << 6);
    CHECK((seen == std::vector<bool>{false, true}));
    // PC10 pulled up by the chip, PA4 pulled down, PB12 driven by the host, PA1 by the board.
    c.w(kGpioC + 0x10, 1u << 10);
    c.w(kGpioC + 4, 0x44444844);
    c.w(kGpioA, 0x44484444);
    CHECK(c.r(kGpioC + 8) & 1u << 10);
    CHECK(!(c.r(kGpioA + 8) & 1u << 4));
    CHECK(c.r(kGpioA + 8) & 1u << 1);
    CHECK(c.r(kGpioB + 8) & 1u << 12);
    c.board.host().begin();
    CHECK(!(c.r(kGpioB + 8) & 1u << 12));
    c.board.host().end();
    CHECK(!(c.r(kGpioC + 8) & 1u << 2));  // nothing drives it
    c.w(kGpioA, 0x44444464);              // PA1 an open-drain output, latch 0
    CHECK(!(c.r(kGpioA + 8) & 1u << 1));
    c.w(kGpioA, 0x44444404);  // analogue reads 0
    CHECK(!(c.r(kGpioA + 8) & 1u << 1));
    c.fine();
    stops([](Chip& s) {
        s.clocks();
        s.w(kGpioA, 0x44444443);
    });  // nothing is known at PA0
    stops([](Chip& s) {
        s.clocks();
        s.w(0x40011400, 0x44444443);
    });
    stops([](Chip& s) {
        s.clocks();
        s.w(kGpioA, 0x4444444C);
    });
}

void motion_chip_exti() {
    Chip c;
    c.clocks();
    c.w(kAfio + 0x14, 1);  // line 12 on port B
    c.w(kExti + 0x08, 1u << 12);
    c.board.host().begin();
    c.board.host().end();
    CHECK(c.r(kExti + 0x14) == 1u << 12);  // it waits, masked
    CHECK(!c.board.irq_line(40));
    c.w(kExti, 1u << 12);
    CHECK(c.board.irq_line(40) && !c.board.irq_line(23));
    c.w(kExti + 0x14, 1u << 12);
    CHECK(!c.board.irq_line(40) && c.r(kExti + 0x14) == 0);
    c.board.host().begin();
    CHECK(c.r(kExti + 0x14) == 0);  // only the rising edge
    c.w(kExti + 0x0C, 1u << 12);
    c.board.host().end();
    c.board.host().begin();
    CHECK(c.board.irq_line(40));
    c.w(kExti + 0x14, 1u << 12);
    // A line the chip drives itself: PC6 on line 6.
    c.w(kAfio + 0x0C, 2u << 8);
    c.w(kExti + 0x0C, 1u << 6 | 1u << 12);
    c.w(kExti, 1u << 6);
    c.w(kGpioC + 0x10, 1u << 6);
    c.w(kGpioC, 0x47444444);
    CHECK(!c.board.irq_line(23));
    c.w(kGpioC + 0x14, 1u << 6);
    CHECK(c.board.irq_line(23));
    c.fine();
}

// TIM1 at 16 kHz on channel 3, ten channels a scan into 32 scans of RAM.
void start_sampling(Chip& c) {
    c.w(kAdc + 0x10, 0x3FFFFFFF & 0x1B6DB6DB);  // 28.5 clocks: 3 for each
    c.w(kAdc + 0x0C, 0x00DB6DB);
    c.w(kAdc + 0x2C, 9u << 20);
    c.w(kAdc + 0x34, 15 | 0 << 5 | 7 << 10 | 8 << 15 | 9 << 20 | 10 << 25);
    c.w(kAdc + 0x30, 12 | 14 << 5 | 6 << 10 | 16 << 15);
    c.w(kAdc + 0x04, 0x100);
    const std::uint32_t cr2 = 1u << 20 | 2u << 17 | 1u << 8 | 1;
    c.w(kAdc + 0x08, cr2);
    c.w(kAdc + 0x08, cr2 | 1u << 3);
    CHECK(c.r(kAdc + 0x08) == cr2);  // calibrated at once
    c.w(kAdc + 0x08, cr2 | 1u << 23);
    for (Addr a = kRam; a < kRam + 640; a += 4)
        c.w(a, 0xFFFFFFFF);
    c.channel(1, kAdc + 0x4C, kRam, 320, 0x5AE);  // circular, both halves, halfwords
    c.w(kTim + 0x1C, 0x68, 2);
    c.w(kTim + 0x20, 0x300, 2);
    c.w(kTim + 0x3C, 999, 2);
    c.w(kTim + 0x2C, 999, 2);
    c.w(kTim + 0x28, 0, 2);
    c.w(kTim + 0x14, 1, 2);
    c.w(kTim + 0x44, 0x8000, 2);
    c.w(kTim + 0x24, 0, 2);
    c.w(kTim, 0x81, 2);
}

void motion_chip_sampling() {
    Chip c;
    c.clocks();
    start_sampling(c);
    // The match at 999 counts of 62.5 ns, then 10 x 41 clocks of 8 MHz.
    const Picoseconds first = 999 * 62'500 + 410 * 125'000, period = 62'500'000;
    c.run(first - 1);
    CHECK(c.left(1) == 320);
    c.run(1);
    CHECK(c.left(1) == 310);
    CHECK(c.r(kRam, 2) <= 4095 && c.r(kRam + 18, 2) <= 4095 && c.r(kRam + 20, 2) == 0xFFFF);
    c.run(15 * period - 1);
    CHECK(c.left(1) == 170 && c.r(kDma) == 0 && !c.board.irq_line(11));
    c.run(1);
    CHECK(c.left(1) == 160 && c.r(kDma) == 5 && c.board.irq_line(11));
    c.w(kDma + 4, 4);
    CHECK(c.r(kDma) == 0 && !c.board.irq_line(11));
    c.run(16 * period);
    CHECK(c.left(1) == 320 && c.r(kDma) == 3 && c.board.irq_line(11));
    c.w(kDma + 4, 1);
    CHECK(c.r(kDma) == 0);
    // A second holds 16000 scans.
    c.run(1000 * kMs - 32 * period);
    CHECK(c.left(1) == 320);
    c.run(period);
    CHECK(c.left(1) == 310);
    c.w(kTim, 0x80, 2);
    c.run(kMs);
    CHECK(c.left(1) == 310);
    // It goes on from the count it stopped at, 819: 180 counts to the match and the scan.
    c.w(kTim, 0x81, 2);
    c.run(period - 1);
    CHECK(c.left(1) == 310);
    c.run(1);
    CHECK(c.left(1) == 300);
    c.fine();
}

// SPI2 as the program sets it up, with 59 bytes prepared each way at 0x100 and 0x200.
void prepare_link(Chip& c, std::uint32_t lsb_first = 0x80) {
    c.clocks();
    c.w(kSpi, 0x203 | lsb_first, 2);
    c.w(kSpi, 0x243 | lsb_first, 2);
    for (unsigned i = 0; i < 59; ++i) {
        c.w(kRam + 0x100 + i, 0, 1);
        c.w(kRam + 0x200 + i, 0xA1 + i, 1);
    }
    c.channel(4, kSpi + 0x0C, kRam + 0x100, 59, 0x8A);
    c.w(kSpi + 4, 1, 2);
    c.channel(5, kSpi + 0x0C, kRam + 0x200, 59, 0x9A);
    c.w(kSpi + 4, 3, 2);
}

void motion_chip_spi_frame() {
    Chip c;
    prepare_link(c);
    // The first answer byte is in DR before the frame.
    CHECK(c.left(5) == 58 && c.r(kSpi + 8, 2) == 0 && c.left(4) == 59);
    SpiDevice& host = c.board.host();
    host.begin();
    for (unsigned i = 0; i < 59; ++i)
        CHECK(host.exchange(i + 1) == 0xA1 + i);
    host.end();
    CHECK(c.left(4) == 0 && c.left(5) == 0);
    CHECK((c.r(kSpi + 8, 2) & 0xF3) == 2);
    CHECK(c.board.irq_line(14) && c.board.irq_line(15));
    for (unsigned i = 0; i < 59; ++i)
        CHECK(c.r(kRam + 0x100 + i, 1) == i + 1);
    c.fine();

    // Most significant bit first on the chip's side: the bits come out turned round.
    Chip m;
    prepare_link(m, 0);
    CHECK(m.board.host().exchange(0x01) == 0x85);  // 0xA1
    CHECK(m.r(kRam + 0x100, 1) == 0x80);
    m.fine();
}

void motion_chip_spi_lengths() {
    Chip c;
    prepare_link(c);
    for (unsigned i = 0; i < 58; ++i)
        c.board.host().exchange(i);
    CHECK(c.left(4) == 1 && c.left(5) == 0);
    CHECK((c.r(kSpi + 8, 2) & 0xF3) == 0);  // the last answer byte is still in DR
    Chip l;
    prepare_link(l);
    for (unsigned i = 0; i < 60; ++i)
        l.board.host().exchange(i);
    CHECK(l.left(4) == 0 && l.left(5) == 0);
    CHECK((l.r(kSpi + 8, 2) & 0xF3) == 3);  // a byte nothing took
    CHECK(l.r(kRam + 0x100 + 58, 1) == 58);
    // Off, held or without the port, the line reads as high.
    Chip o;
    CHECK(o.board.host().exchange(0) == 0xFF);
}

// The bus's far end, which keeps what it is told.
struct Fake : Stm32I2cSlave {
    std::string log;
    std::uint8_t next = 0x10;
    bool start(std::uint8_t a) override {
        log += "S" + std::to_string(a) + " ";
        return a >> 1 == 12;
    }
    bool write(std::uint8_t b) override {
        log += "W" + std::to_string(b) + " ";
        return true;
    }
    std::uint8_t read() override {
        log += "R ";
        return next++;
    }
    void stop() override { log += "P"; }
};

struct I2cBench {
    Diagnostics diag;
    Scheduler scheduler;
    Stm32Clocks clocks{16'000'000, 16'000'000, 16'000'000, 16'000'000, 8'000'000};
    std::map<unsigned, bool> lines;
    Stm32Wires wires{diag, scheduler, clocks, [this](unsigned n, bool v) { lines[n] = v; },
                     [](std::function<void()> f) { f(); }};
    Bytes ram = Bytes(64, 0);
    Stm32Dma dma{wires,
                 [this](Addr a, unsigned size, bool) { return a + size <= ram.size() ? ram.data() + a : nullptr; }};
    Fake slave;
    Stm32I2c i2c{wires, dma, slave};
    I2cBench() {
        dma.on_enable = [this](unsigned) { i2c.pump(); };
        w(0x1C, 0x800E);  // 380 kHz of 16 MHz
        w(0x00, 0x401);
    }
    void w(Addr a, std::uint32_t v) { i2c.write(a, 2, v); }
    std::uint32_t r(Addr a) { return i2c.read(a, 2); }
    void run() { scheduler.advance(kMs); }
    // SR2 after SR1, as one look at the event, which clears ADDR.
    std::uint32_t event() {
        const std::uint32_t one = r(0x14);
        return one | r(0x18) << 16;
    }
    void channel(unsigned n, Addr memory, unsigned count, std::uint32_t ccr) {
        const Addr base = 0x08 + 0x14 * (n - 1);
        dma.write(base, 4, 0);
        dma.write(base + 8, 4, 0x40005410);
        dma.write(base + 12, 4, memory);
        dma.write(base + 4, 4, count);
        dma.write(base, 4, ccr | 1);
    }
    void start() {
        w(0x00, r(0x00) | 0x100);
        run();
        CHECK(event() == 0x00030001);
    }
    void fine() {
        if (diag.stopped())
            throw TestFailure(diag.report().kind + ": " + diag.report().detail);
    }
    // The register's address by DMA, then a repeated start for reading.
    void address(std::uint8_t reg) {
        w(0x04, 0x300);  // event and error interrupts
        ram[0] = reg;
        start();
        CHECK(lines[31]);
        w(0x04, 0xB00);
        channel(6, 0, 1, 0x9A);
        w(0x10, 24);
        CHECK(!lines[31]);
        run();
        CHECK(event() == 0x00070082);
        run();
        CHECK(lines[31] && event() == 0x00070084);
    }
};

void motion_chip_i2c_write() {
    I2cBench b;
    b.ram[1] = 7;
    b.ram[2] = 8;
    b.address(10);
    b.channel(6, 1, 2, 0x9A);
    b.run();
    CHECK(b.event() == 0x00070084);
    b.w(0x00, b.r(0x00) | 0x200);
    b.run();
    CHECK(b.event() == 0 && !(b.r(0x00) & 0x200) && !b.lines[31]);
    CHECK(b.slave.log == "S24 W10 W7 W8 P");
    b.fine();
}

void motion_chip_i2c_read() {
    // One byte: no DMA, the acknowledge off before the address, the stop after it.
    I2cBench one;
    one.address(3);
    one.start();
    one.w(0x00, one.r(0x00) & ~0x400u);
    one.w(0x04, 0x700);
    one.w(0x10, 25);
    one.run();
    CHECK(one.event() == 0x00030002);
    one.w(0x00, one.r(0x00) | 0x200);
    one.run();
    CHECK(one.lines[31] && one.r(0x14) == 0x40);
    CHECK(one.r(0x10) == 0x10 && one.r(0x14) == 0);
    CHECK(one.slave.log == "S24 W3 S25 R P");
    one.fine();

    // Two bytes and more: the DMA's last one is not acknowledged, then comes the stop.
    for (const unsigned n : {2u, 6u}) {
        I2cBench b;
        b.address(3);
        b.start();
        b.w(0x04, 0x1B00);  // DMA, its last transfer
        b.channel(7, 1, n, 0x8A);
        b.w(0x10, 25);
        b.run();
        CHECK(b.event() == 0x00030002);
        b.run();
        std::string log = "S24 W3 S25 ";
        for (unsigned i = 0; i < n; ++i) {
            CHECK(b.ram[1 + i] == 0x10 + i);
            log += "R ";
        }
        CHECK(b.ram[1 + n] == 0 && b.lines[17] && b.slave.log == log);
        b.w(0x00, b.r(0x00) | 0x200);
        b.run();
        CHECK(b.event() == 0 && b.slave.log == log + "P");
        b.fine();
    }
}

void motion_chip_i2c_nobody() {
    I2cBench b;
    b.w(0x04, 0x300);
    b.start();
    b.w(0x10, 0x3C);
    b.run();
    CHECK(b.r(0x14) == 0x400 && b.lines[32] && !b.lines[31]);
    b.w(0x14, 0);
    CHECK(b.r(0x14) == 0 && !b.lines[32]);
    b.w(0x00, 0);  // off and on again, as the program recovers
    b.w(0x00, 1);
    CHECK(b.r(0x18) == 0 && b.slave.log == "S60 P");
    b.fine();

    // On the board, at the pace of its clocks.
    Chip c;
    c.clocks();
    c.w(kI2c + 0x1C, 0x800E, 2);
    c.w(kI2c, 1, 2);
    c.w(kI2c + 4, 0x300, 2);
    c.w(kI2c, 0x101, 2);
    c.run(3 * kUs);  // a bit is 42 clocks of 16 MHz
    CHECK(c.r(kI2c + 0x14, 2) == 1 && c.board.irq_line(31));
    c.w(kI2c + 0x10, 0x3C, 2);
    c.run(23 * kUs);
    CHECK(c.r(kI2c + 0x14, 2) == 0);
    c.run(kUs);
    CHECK(c.r(kI2c + 0x14, 2) == 0x400 && c.board.irq_line(32));
    c.fine();
}

void unlock(Chip& c) {
    c.w(kFlashControl + 4, 0x45670123);
    c.w(kFlashControl + 4, 0xCDEF89AB);
}

void motion_chip_flash() {
    Chip c;
    CHECK(c.r(kFlashControl + 0x10) == 0x80);
    c.w(kFlashControl + 0x10, 2);  // locked: nothing is taken
    CHECK(c.r(kFlashControl + 0x10) == 0x80 && !c.board.flash_written());
    unlock(c);
    CHECK(c.r(kFlashControl + 0x10) == 0);
    c.w(kFlashControl + 0x10, 1);
    c.w(kCalibration, 0x1234, 2);
    CHECK(c.r(kFlashControl + 0x0C) == 1);
    c.run(50 * kUs - 1);
    CHECK(c.r(kFlashControl + 0x0C) == 1 && c.r(kCalibration, 2) == 0xFFFF);
    c.run(1);
    CHECK(c.r(kFlashControl + 0x0C) == 0x20 && c.r(kCalibration, 2) == 0x1234);
    CHECK(c.board.flash()[0xF400] == 0x34 && c.board.flash_written());
    c.w(kFlashControl + 0x0C, 0x34);
    c.w(kCalibration, 0x5678, 2);  // not erased
    CHECK(c.r(kFlashControl + 0x0C) == 4 && c.r(kCalibration, 2) == 0x1234);
    c.w(kFlashControl + 0x0C, 4);
    c.w(kFlashControl + 0x10, 2);
    c.w(kFlashControl + 0x14, kCalibration + 2);
    c.w(kFlashControl + 0x10, 0x42);
    c.run(20 * kMs - 1);
    CHECK(c.r(kFlashControl + 0x0C) == 1 && c.r(kCalibration, 2) == 0x1234);
    c.run(1);
    CHECK(c.r(kFlashControl + 0x0C) == 0x20 && c.r(kCalibration, 2) == 0xFFFF && c.r(kFlashControl + 0x10) == 2);
    c.w(kFlashControl + 0x10, 0x80);
    CHECK(c.r(kFlashControl + 0x10) == 0x80);
    c.fine();
    stops([](Chip& s) { s.w(kCalibration, 0, 2); });  // no PG
    stops([](Chip& s) { s.w(kFlashControl + 4, 0x12345678); });
    stops([](Chip& s) {
        unlock(s);
        s.w(kFlashControl + 0x10, 1);
        s.w(0x0800F3FE, 0, 2);
    });
    stops([](Chip& s) {
        unlock(s);
        s.w(kFlashControl + 0x10, 1);
        s.w(kCalibration, 0, 4);
    });
    stops([](Chip& s) {
        unlock(s);
        s.w(kFlashControl + 0x10, 2);
        s.w(kFlashControl + 0x14, 0x08003000);
        s.w(kFlashControl + 0x10, 0x42);
    });
    stops([](Chip& s) {
        unlock(s);
        s.w(kFlashControl + 0x10, 4);
    });  // all of it
}

void motion_chip_watchdog() {
    Chip c;
    c.clocks();
    c.w(kRcc + 0x24, 1u << 24);
    c.w(kRam, 0x11223344);
    unlock(c);
    c.w(kFlashControl + 0x10, 1);
    c.w(kCalibration, 0x1234, 2);
    c.run(kMs);
    c.w(kIwdg, 0x5555);
    c.w(kIwdg + 4, 3);  // by 32
    c.w(kIwdg + 8, 1249);
    c.w(kIwdg, 0xAAAA);
    c.w(kIwdg, 0xCCCC);
    c.run(999 * kMs);
    CHECK(c.r(kRam) == 0x11223344 && c.r(kRcc + 0x24) == 0);
    c.w(kIwdg, 0xAAAA);
    c.run(1000 * kMs - 1);
    CHECK(c.r(kRam) == 0x11223344);
    c.run(1);
    CHECK(c.r(kRam) == 0 && c.r(kRcc) == 0x83 && c.r(kRcc + 0x24) == (1u << 29 | 1u << 26));
    CHECK(c.r(kCalibration, 2) == 0x1234 && c.r(kFlashControl + 0x10) == 0x80);
    c.run(2000 * kMs);  // it stays off
    CHECK(c.r(kRcc + 0x24) == (1u << 29 | 1u << 26));
    c.fine();
}

void motion_chip_stop() {
    Chip c;
    c.clocks();
    start_sampling(c);
    c.w(kAfio + 0x14, 1);
    c.w(kExti + 0x08, 1u << 12);
    c.w(kExti, 1u << 12);
    c.run(kMs);
    const std::uint32_t left = c.left(1);
    CHECK(!c.board.idle());
    c.board.enter_stop();
    CHECK(c.board.idle());
    CHECK(c.board.run_until(c.board.now() + 100 * kMs));
    CHECK(c.left(1) == left);
    c.board.host().begin();
    CHECK(c.board.host().exchange(0) == 0xFF && c.board.idle());
    c.board.host().end();  // the edge wakes it
    CHECK(!c.board.idle() && c.board.irq_line(40));
    CHECK((c.r(kRcc + 0x04) & 0xF) == 0 && !(c.r(kRcc) & (1u << 24 | 1u << 16)));
    // The timer counts on, at half the pace: a sample every 125 us.
    c.run(300 * kUs);
    const std::uint32_t woken = c.left(1);
    CHECK(woken != left);
    c.run(kMs);
    CHECK((woken + 320 - c.left(1)) % 320 == 8 * 10);
    c.fine();
}

void motion_chip_reset() {
    Chip c;
    c.clocks();
    c.w(kGpioC + 0x10, 1u << 6);
    c.w(kGpioC, 0x47444444);
    c.w(kGpioC + 0x14, 1u << 6);
    c.w(kRam, 5);
    CHECK(!c.board.host_line() && !c.board.idle());
    c.board.set_reset(true);
    CHECK(c.board.host_line() && c.board.idle());
    CHECK(c.r(kRam) == 0 && c.r(kRcc) == 0x83 && c.r(kRcc + 0x18) == 0);
    c.board.set_power(false);
    CHECK(!c.board.host_line() && c.board.idle());
    CHECK(c.board.run_until(5 * kMs) && c.board.now() == 5 * kMs);
    c.fine();

    Diagnostics diag;
    MotionBoard board(image(), diag);
    CHECK(board.idle() && !board.host_line());
    board.set_power(true);
    CHECK(!diag.stopped());
    board.set_reset(false);  // port 27 was never raised: motion_chip_loader
    CHECK(!diag.stopped() && board.idle());
    Diagnostics other;
    CHECK(throws<FormatError>([&] { MotionBoard bad(Bytes(100, 0), other); }));
}

void motion_chip_serial() {
    Chip c;
    c.clocks();
    c.w(kUsart + 8, 139, 2);  // 115200 of 16 MHz
    c.w(kUsart + 0x0C, 0x200C, 2);
    CHECK(c.r(kUsart, 2) == 0xC0 && !c.board.irq_line(37));
    c.w(kUsart + 0x0C, 0x208C, 2);
    CHECK(c.board.irq_line(37));
    c.w(kUsart + 4, 'a', 2);
    CHECK(c.r(kUsart, 2) == 0x80);  // in the shift register at once
    c.w(kUsart + 4, 'b', 2);
    CHECK(c.r(kUsart, 2) == 0 && !c.board.irq_line(37));
    c.run(87 * kUs);  // ten bits of 8.7 us
    CHECK(c.r(kUsart, 2) == 0x80 && c.board.irq_line(37));
    c.run(87 * kUs);
    CHECK(c.r(kUsart, 2) == 0xC0);
    c.fine();
}

}  // namespace

void register_motion_chip_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(motion_chip_clocks);
    T(motion_chip_own_times);
    T(motion_chip_own_wakes);
    T(motion_chip_gates);
    T(motion_chip_loader);
    T(motion_chip_unknown);
    T(motion_chip_gpio);
    T(motion_chip_exti);
    T(motion_chip_sampling);
    T(motion_chip_spi_frame);
    T(motion_chip_spi_lengths);
    T(motion_chip_i2c_write);
    T(motion_chip_i2c_read);
    T(motion_chip_i2c_nobody);
    T(motion_chip_flash);
    T(motion_chip_watchdog);
    T(motion_chip_stop);
    T(motion_chip_reset);
    T(motion_chip_serial);
#undef T
}
