#include "hw/motion/motion_board.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include "hw/motion/ak8975.h"
#include "hw/motion/motion_pose.h"
#include "hw/motion/motion_sensors.h"
#include "hw/motion/stm32_adc.h"
#include "hw/motion/stm32_dma.h"
#include "hw/motion/stm32_gpio.h"
#include "hw/motion/stm32_i2c.h"
#include "hw/motion/stm32_misc.h"
#include "hw/motion/stm32_rcc.h"
#include "hw/motion/stm32_spi.h"

namespace vitaemu {
namespace {

constexpr Addr kFlash = 0x08000000, kProgram = 0x08003000, kRam = 0x20000000;
constexpr std::uint32_t kRamSize = 0x5000;                // docs/STANDINS.md, 208
constexpr std::uint32_t kLoaderInfo = 0x200;              // all of the loader that is there: 207
constexpr Picoseconds kScanStep = 62'500'000;             // the console's movement goes on in these
constexpr std::uint64_t kSettled = 32000, kShake = 4000;  // steps: two seconds, and a period of the shaking
constexpr unsigned kA = 0, kB = 1, kC = 2;
constexpr Picoseconds kSupplyToReset = 2'500'000'000;  // its reset goes on so long after the supply is there
constexpr Picoseconds kWakes = 3'600'000, kWakesLowPower = 5'400'000;  // from STOP, by its regulator's mode

// Of the loader's 12 KiB only its version, the board and the type can be read.
class LoaderArea : public Device {
public:
    explicit LoaderArea(ByteSpan flash) : flash_(flash) {}
    const char* name() const override { return "motion chip loader"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        if (offset < kLoaderInfo || offset + size > kLoaderInfo + 4)
            throw UnmappedOffset(name(), offset);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= std::uint32_t{flash_[offset + i]} << 8 * i;
        return value;
    }
    void write(Addr offset, unsigned /*size*/, std::uint32_t /*value*/) override {
        throw UnmappedOffset(name(), offset);
    }

private:
    ByteSpan flash_;
};

// The rest of the flash: the processor reads it directly, and a write programs it.
class FlashArray : public Device {
public:
    FlashArray(ByteSpan flash, Stm32Flash& controller) : flash_(flash), controller_(controller) {}
    const char* name() const override { return "motion chip flash"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        if (std::uint64_t{offset} + size > flash_.size() - (kProgram - kFlash))
            throw UnmappedOffset(name(), offset);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; ++i)
            value |= std::uint32_t{flash_[kProgram - kFlash + offset + i]} << 8 * i;
        return value;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        controller_.program(kProgram + offset, size, value);
    }

private:
    ByteSpan flash_;
    Stm32Flash& controller_;
};

Bytes checked(Bytes flash) {
    if (flash.size() != MotionBoard::kFlashSize)
        throw FormatError("the motion chip's flash has " + std::to_string(flash.size()) + " bytes, not 65536");
    return flash;
}

}  // namespace

struct MotionBoard::Chip {
    struct Host : SpiDevice {
        Chip& c;
        explicit Host(Chip& chip) : c(chip) {}
        void begin() override {
            if (c.loader) {
                c.diag.stop("motion chip",
                            "a frame for the loader, which is not there: port 27 was low at the end of the reset");
            }
            c.pins.set_external(kB, 12, false);
        }
        std::uint32_t exchange(std::uint32_t word) override {
            // Off or in STOP, the line reads as high.
            return c.running() && !c.stopped ? c.spi->exchange(static_cast<std::uint8_t>(word)) : 0xFF;
        }
        void end() override { c.pins.set_external(kB, 12, true); }
    };
    struct Compass : Stm32I2cSlave {
        Ak8975& part;
        explicit Compass(Ak8975& p) : part(p) {}
        bool start(std::uint8_t address) override { return part.start(address); }
        bool write(std::uint8_t byte) override { return part.write(byte); }
        std::uint8_t read() override { return part.read(); }
        void stop() override { part.stop(); }
    };

    Diagnostics& diag;
    Bytes flash;
    const unsigned board_type;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(kRamSize);
    Scheduler scheduler;
    Bus bus;
    CortexM3 cpu{{kProgram, std::span(flash).subspan(kProgram - kFlash)}, {kRam, ram->bytes()}, bus, diag};

    Stm32Clocks clocks;
    Stm32Wires wires{diag, scheduler, clocks, [this](unsigned line, bool level) { irq(line, level); },
                     [this](std::function<void()> fn) {
                         if (!in_run) {
                             fn();
                             return;
                         }
                         later.push_back(std::move(fn));
                         cpu.end_run();
                     }};

    MotionPose pose;
    Picoseconds pose_time = 0;
    MotionSensors sensors;
    Ak8975 ak;
    Compass compass{ak};

    Stm32Pins pins;
    std::shared_ptr<Stm32Rcc> rcc = std::make_shared<Stm32Rcc>(wires, clocks);
    std::shared_ptr<Stm32Exti> exti = std::make_shared<Stm32Exti>(wires);
    std::shared_ptr<Stm32Afio> afio = std::make_shared<Stm32Afio>(wires, pins);
    std::array<std::shared_ptr<Stm32Gpio>, Stm32Pins::kPorts> gpio;
    std::shared_ptr<Stm32Dma> dma =
        std::make_shared<Stm32Dma>(wires, [this](Addr a, unsigned size, bool write) { return memory(a, size, write); });
    std::shared_ptr<Stm32Dma2> dma2 = std::make_shared<Stm32Dma2>(wires);
    std::shared_ptr<Stm32Adc> adc = std::make_shared<Stm32Adc>(wires, *dma);
    std::shared_ptr<Stm32Adc2> adc2 = std::make_shared<Stm32Adc2>(wires);
    std::shared_ptr<Stm32Tim1> tim = std::make_shared<Stm32Tim1>(wires, *adc);
    std::shared_ptr<Stm32Spi> spi = std::make_shared<Stm32Spi>(wires, *dma);
    std::shared_ptr<Stm32I2c> i2c = std::make_shared<Stm32I2c>(wires, *dma, compass);
    std::shared_ptr<Stm32Flash> flash_control = std::make_shared<Stm32Flash>(wires, flash);
    std::shared_ptr<Stm32Iwdg> iwdg = std::make_shared<Stm32Iwdg>(wires);
    std::shared_ptr<Stm32Pwr> pwr = std::make_shared<Stm32Pwr>(wires);
    std::shared_ptr<Stm32Usart> usart = std::make_shared<Stm32Usart>(wires);
    Host host{*this};

    std::vector<std::function<void()>> later;
    std::uint64_t lines = 0;  // of the processor's interrupts
    bool power = false, held = true, program_select = false;
    bool loader = false;  // the chip is in it, and waits for frames
    bool timed = false;
    std::uint64_t waking = 0;  // the event at the end of it
    Picoseconds supplied = 0;
    bool in_run = false, started = false, stopped = false, compass_on = false, host_high = false;
    std::function<void(bool)> on_host_line;

    Chip(Bytes image, Diagnostics& d)
        : diag(d),
          flash(checked(std::move(image))),
          board_type(flash[kLoaderInfo + 3] == 6 ? 6 : 7),
          sensors(SensorScale{}, board_type),
          ak(scheduler, [this] { return field(); }, [this](bool ready) { pins.set_external(kB, 8, ready); }) {
        for (unsigned port = 0; port < gpio.size(); ++port)
            gpio[port] = std::make_shared<Stm32Gpio>(wires, pins, port, port > 3);  // E to G are not on this package
        clocks_of_blocks();
        connect();
        map();
        pins.set_pull(kA, 1);  // the compass's power, and its bus
        pins.set_pull(kB, 6);
        pins.set_pull(kB, 7);
        pins.set_pull(kC, 6);  // the line to the host
        pins.set_external(kB, 12, true);
        pins.set_external(kB, 8, false);
        reset_blocks();
    }

    void clocks_of_blocks() {
        const auto gated = [this](Stm32Block& block, Stm32Gate gate) {
            block.clocked = [this, gate] { return rcc->enabled(gate); };
        };
        for (unsigned port = 0; port < gpio.size(); ++port)
            gated(*gpio[port], static_cast<Stm32Gate>(static_cast<unsigned>(Stm32Gate::GpioA) + port));
        gated(*afio, Stm32Gate::Afio);
        gated(*dma, Stm32Gate::Dma1);
        gated(*dma2, Stm32Gate::Dma2);
        gated(*adc, Stm32Gate::Adc1);
        gated(*adc2, Stm32Gate::Adc2);
        gated(*tim, Stm32Gate::Tim1);
        gated(*spi, Stm32Gate::Spi2);
        gated(*i2c, Stm32Gate::I2c1);
        gated(*usart, Stm32Gate::Usart1);
        gated(*pwr, Stm32Gate::Pwr);
    }

    void connect() {
        rcc->before_change = [this] { tim->halt(); };
        rcc->after_change = [this] { tim->resume(); };
        rcc->on_reset = [this](Stm32Gate gate) { reset_block(gate); };
        tim->frozen = [this] { return stopped; };
        pins.on_edge = [this](unsigned line, bool level) { exti->edge(line, level); };
        pins.on_change = [this] { outputs(); };
        exti->on_pending = [this] { wake(); };
        dma->on_enable = [this](unsigned channel) {
            if (channel == 4 || channel == 5)
                spi->pump();
            if (channel == 6 || channel == 7)
                i2c->pump();
        };
        adc->begin_scan = [this] {
            move();
            sensors.begin_scan(pose);
        };
        adc->convert = [this](unsigned channel) { return sensors.convert(channel); };
        flash_control->on_changed = [this](Addr a, std::uint32_t size) { cpu.flash_changed(a, size); };
        iwdg->on_expire = [this] { restart(Stm32Rcc::kWatchdogReset | Stm32Rcc::kPinReset); };
        ak.on_unknown = [this](std::uint8_t reg, bool write) {
            diag.stop("motion chip", std::string("compass: register ") + std::to_string(reg) +
                                         (write ? " written" : " read") + ", which it does not have");
        };
    }

    void map() {
        bus.map_ram(kRam, ram, 0, kRamSize, "motion chip RAM");
        bus.map_device(kFlash, kProgram - kFlash, std::make_shared<LoaderArea>(flash));
        bus.map_device(kProgram, static_cast<Addr>(kFlashSize - (kProgram - kFlash)),
                       std::make_shared<FlashArray>(flash, *flash_control));
        bus.map_device(0x40003000, 0x400, iwdg);
        bus.map_device(0x40003800, 0x400, spi);
        bus.map_device(0x40005400, 0x400, i2c);
        bus.map_device(0x40007000, 0x400, pwr);
        bus.map_device(0x40010000, 0x400, afio);
        bus.map_device(0x40010400, 0x400, exti);
        for (unsigned port = 0; port < gpio.size(); ++port)
            bus.map_device(0x40010800 + 0x400 * port, 0x400, gpio[port]);
        bus.map_device(0x40012400, 0x400, adc);
        bus.map_device(0x40012800, 0x400, adc2);
        bus.map_device(0x40012C00, 0x400, tim);
        bus.map_device(0x40013800, 0x400, usart);
        bus.map_device(0x40020000, 0x400, dma);
        bus.map_device(0x40020400, 0x400, dma2);
        bus.map_device(0x40021000, 0x400, rcc);
        bus.map_device(0x40022000, 0x400, flash_control);
        bus.set_observer(&diag);
        diag.mask_range(0x40013804, 4);  // the serial text is the firmware's
        diag.mask_range(kProgram, static_cast<Addr>(kFlashSize - (kProgram - kFlash)));
    }

    bool running() const { return power && !held && !loader; }

    std::uint8_t* memory(Addr a, unsigned size, bool write) {
        if (a >= kRam && a - kRam <= kRamSize - size)
            return ram->bytes().data() + (a - kRam);
        if (!write && a >= kProgram && a - kFlash <= kFlashSize - size)
            return flash.data() + (a - kFlash);
        return nullptr;
    }

    void irq(unsigned line, bool level) {
        if ((lines >> line & 1) == static_cast<std::uint64_t>(level))
            return;
        lines ^= 1ull << line;
        cpu.set_irq(line, level);
    }

    // What the chip's outputs do on the board.
    void outputs() {
        sensors.set_gyro_standby(pins.drives(kC, 8).value_or(false));
        const bool on = running() && !pins.level(kA, 1);  // low is on
        if (on != compass_on) {
            compass_on = on;
            ak.set_power(on);
        }
        const bool high = power && pins.level(kC, 6);
        if (high != host_high) {
            host_high = high;
            if (on_host_line)
                on_host_line(high);
        }
    }

    // The pose as it is now.
    void move() {
        std::uint64_t steps = (scheduler.now() - pose_time) / kScanStep;
        pose_time += steps * kScanStep;
        // After two seconds it is where it shall be: only the shaking's phase goes on.
        if (steps > kSettled)
            steps = kSettled + (steps - kSettled) % kShake;
        while (steps--)
            pose.advance(kScanStep);
    }

    Vec3 field() {
        move();
        return compass_axes(pose.field(), board_type);
    }

    void reset_block(Stm32Gate gate) {
        const auto n = static_cast<unsigned>(gate);
        const unsigned port = n - static_cast<unsigned>(Stm32Gate::GpioA);
        if (port < gpio.size()) {
            gpio[port]->reset();
            return;
        }
        switch (gate) {
        case Stm32Gate::Afio: afio->reset(); break;
        case Stm32Gate::Adc1: adc->reset(); break;
        case Stm32Gate::Tim1: tim->reset(); break;
        case Stm32Gate::Usart1: usart->reset(); break;
        case Stm32Gate::Spi2: spi->reset(); break;
        case Stm32Gate::I2c1: i2c->reset(); break;
        case Stm32Gate::Pwr: pwr->reset(); break;
        default: break;  // a block that is not there
        }
    }

    // Everything but the flash, as after a reset and the loader: docs/STANDINS.md, 207.
    void reset_blocks() {
        later.clear();
        scheduler.cancel(std::exchange(waking, 0));
        stopped = started = false;
        rcc->reset();
        exti->reset();
        dma->reset();
        tim->reset();
        adc->reset();
        spi->reset();
        i2c->reset();
        usart->reset();
        flash_control->reset();
        iwdg->reset();
        pwr->reset();
        pins.reset_ports();
        afio->reset();
        std::ranges::fill(ram->bytes(), std::uint8_t{0});
        cpu.reset();
        lines = 0;
    }

    void restart(std::uint32_t cause) {
        reset_blocks();
        rcc->set_reset_flags(cause);
    }

    void set_lines(bool next_power, bool next_held) {
        const bool was = power && !held;
        const bool was_powered = power;
        if (next_power && !was_powered) {
            rcc->set_reset_flags(Stm32Rcc::kPowerReset);
            supplied = scheduler.now();
        }
        power = next_power;
        held = next_held;
        const bool on = power && !held;
        if (was != on) {
            loader = on && !program_select;
            reset_blocks();
            if (!power)
                rcc->power_lost();
        }
        if (!was && on)
            rcc->set_reset_flags(Stm32Rcc::kPinReset);
        outputs();
    }

    void enter_stop() {
        if (pwr->standby()) {
            diag.stop("motion chip", "PWR: standby instead of STOP");
            return;
        }
        tim->halt();  // every clock but the watchdog's stands
        stopped = true;
        if (exti->pending())
            awake();
    }

    void wake() {
        if (waking)
            return;
        if (!stopped || !timed) {
            awake();
            return;
        }
        waking = scheduler.schedule(pwr->low_power() ? kWakesLowPower : kWakes, [this] {
            waking = 0;
            awake();
        });
    }

    void awake() {
        if (stopped) {
            stopped = false;
            rcc->leave_stop();
        }
        cpu.wake_event();
    }

    static std::uint64_t cycles(Picoseconds time, Picoseconds cycle) {
        return std::max<std::uint64_t>((time + cycle - 1) / cycle, 1);
    }

    bool run_until(Picoseconds time) {
        while (!diag.stopped() && scheduler.now() < time) {
            const Picoseconds left = time - scheduler.now();
            const Picoseconds next = std::min(left, scheduler.until_next_event());
            if (!running()) {
                scheduler.advance(left);
                break;
            }
            if (stopped) {
                scheduler.advance(next);
                continue;
            }
            if (!started) {
                if (timed && scheduler.now() < supplied + kSupplyToReset) {
                    scheduler.advance(std::min(next, supplied + kSupplyToReset - scheduler.now()));
                    continue;
                }
                started = true;
                cpu.start(kProgram);
            }
            const Picoseconds cycle = stm32_cycles(1, clocks.hclk);
            if (cpu.sleeping()) {
                if (cpu.deep_sleep() && !exti->pending()) {
                    enter_stop();
                    continue;
                }
                const std::uint64_t n =
                    std::max<std::uint64_t>(std::min(cycles(next, cycle), cpu.cycles_to_systick()), 1);
                cpu.pass(n);
                scheduler.advance(n * cycle);
                continue;
            }
            in_run = true;
            const RunResult result = cpu.run(cycles(next, cycle));
            in_run = false;
            scheduler.advance(result.cycles * cycle);
            for (auto& i : later)
                i();
            later.clear();
            if (cpu.reset_requested())
                restart(Stm32Rcc::kSoftwareReset | Stm32Rcc::kPinReset);
        }
        return !diag.stopped();
    }
};

MotionBoard::MotionBoard(Bytes flash, Diagnostics& diagnostics)
    : chip_(std::make_unique<Chip>(std::move(flash), diagnostics)) {}
MotionBoard::~MotionBoard() = default;

void MotionBoard::take_time() {
    chip_->timed = true;
    chip_->rcc->take_time();
    chip_->adc->take_time();
}
bool MotionBoard::run_until(Picoseconds time) { return chip_->run_until(time); }
Picoseconds MotionBoard::now() const { return chip_->scheduler.now(); }
bool MotionBoard::idle() const {
    return !chip_->running() || (chip_->stopped && !chip_->waking && !chip_->iwdg->running());
}
void MotionBoard::set_power(bool on) { chip_->set_lines(on, chip_->held); }
void MotionBoard::set_reset(bool held) { chip_->set_lines(chip_->power, held); }
void MotionBoard::set_program_select(bool high) { chip_->program_select = high; }
bool MotionBoard::host_line() const { return chip_->host_high; }
void MotionBoard::on_host_line(std::function<void(bool)> line) { chip_->on_host_line = std::move(line); }
SpiDevice& MotionBoard::host() { return chip_->host; }
void MotionBoard::set_motion(const Controls::Motion& motion) {
    chip_->move();
    chip_->pose.set(motion);
}
ConsoleAxes MotionBoard::axes() {
    chip_->move();
    return chip_->pose.axes();
}
ByteSpan MotionBoard::flash() const { return chip_->flash; }
bool MotionBoard::flash_written() const { return chip_->flash_control->written(); }
std::uint64_t MotionBoard::instructions() const { return chip_->cpu.instructions(); }
Bus& MotionBoard::bus() { return chip_->bus; }
CortexM3& MotionBoard::cpu() { return chip_->cpu; }
Scheduler& MotionBoard::scheduler() { return chip_->scheduler; }
bool MotionBoard::irq_line(unsigned line) const { return chip_->lines >> line & 1; }
void MotionBoard::enter_stop() { chip_->enter_stop(); }

}  // namespace vitaemu
