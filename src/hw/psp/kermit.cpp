#include "hw/psp/kermit.h"

#include <algorithm>
#include <utility>

namespace vitaemu {
namespace {

constexpr std::uint64_t kPsPerSecond = 1'000'000'000'000ull;
constexpr Picoseconds kLongestSlice = 1'000'000'000;  // 1 ms: nothing here overflows within it
// The SRAM's access mode that leaves it to the PSP alone (4 at reset, 10 for both).
constexpr std::uint32_t kPspOnly = 0;
constexpr std::uint32_t kAfterReset = 4;

void words_only(Diagnostics& diag, const Device& device, Addr offset, unsigned size) {
    if (size != 4)
        psp_refuse(diag, "unknown access", device.name(), offset, "only words are known");
}

}  // namespace

// ---------------------------------------------------------------- the lines, PSP side
//
// 0x00 pending, written off with ones; 0x08 enabled; 0x10-0x1C mode and priority, kept; 0x20
// a bit going from 0 to 1 raises the ARM's interrupt. Offsets from 0xBC300030.

class Kermit::Lines : public Device {
public:
    explicit Lines(Kermit& k) : k_(k) {}
    const char* name() const override { return "PSP lines"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        words_only(k_.diag_, *this, offset, size);
        switch (offset) {
        case 0x00: return k_.pending_;
        case 0x08: return k_.enabled_;
        case 0x10: case 0x14: case 0x18: case 0x1C: return kept_[(offset - 0x10) / 4];
        case 0x20: return k_.trigger_;
        default: psp_refuse(k_.diag_, "unknown register", name(), offset, "read");
        }
    }

    void write(Addr offset, unsigned size, std::uint32_t value) override {
        words_only(k_.diag_, *this, offset, size);
        switch (offset) {
        case 0x00: k_.pending_ &= ~value; break;
        case 0x08: k_.enabled_ = value; break;
        case 0x10: case 0x14: case 0x18: case 0x1C: kept_[(offset - 0x10) / 4] = value; break;
        case 0x20: {
            const std::uint32_t rose = value & ~k_.trigger_;
            k_.trigger_ = value;
            for (unsigned line = 0; line < kLines; line++)
                if (rose >> line & 1)
                    k_.psp_raise(line);
            break;
        }
        default: psp_refuse(k_.diag_, "unknown register", name(), offset, "write");
        }
        k_.update_lines();
    }

    void reset() override {
        k_.pending_ = k_.enabled_ = k_.trigger_ = 0;
        kept_ = {};
        k_.update_lines();
    }

private:
    Kermit& k_;
    std::array<std::uint32_t, 4> kept_ = {};
};

// ---------------------------------------------------------------- the ARM's side

// 0x000 + 4n raises line n, 0x080 + 4n lets it through.
class Kermit::ArmLines : public Device {
public:
    explicit ArmLines(Kermit& k) : k_(k) {}
    const char* name() const override { return "PSP lines, the ARM's side"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        check(offset, size);
        return offset < 0x80 ? 0 : k_.let_through_[(offset - 0x80) / 4];
    }

    void write(Addr offset, unsigned size, std::uint32_t value) override {
        check(offset, size);
        if (offset >= 0x80)
            k_.let_through_[(offset - 0x80) / 4] = value;
        else if (value)
            k_.arm_raise(offset / 4);
    }

private:
    void check(Addr offset, unsigned size) {
        words_only(k_.diag_, *this, offset, size);
        if (offset >= 0x100 || (offset & 3))
            psp_refuse(k_.diag_, "unknown register", name(), offset, "not a line");
    }
    Kermit& k_;
};

class Kermit::ArmSram : public Device {
public:
    explicit ArmSram(Kermit& k) : k_(k) {}
    const char* name() const override { return "PSP shared SRAM"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        const std::uint8_t* at = bytes(offset, size);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < size; i++)
            value |= std::uint32_t{at[i]} << (8 * i);
        return value;
    }

    void write(Addr offset, unsigned size, std::uint32_t value) override {
        std::uint8_t* at = bytes(offset, size);
        for (unsigned i = 0; i < size; i++)
            at[i] = static_cast<std::uint8_t>(value >> (8 * i));
        k_.cpu_->invalidate_code(pspmap::sram + offset, size);
    }

private:
    std::uint8_t* bytes(Addr offset, unsigned size) {
        if (offset + size > pspmap::sram_size)
            psp_refuse(k_.diag_, "unknown register", name(), offset, "past its end");
        if (k_.access_[1] == kPspOnly)
            psp_refuse(k_.diag_, "unknown access", name(), offset, "the ARM, while the SRAM is the PSP's");
        return k_.bus_.sram()->bytes().data() + offset;
    }
    Kermit& k_;
};

// Five words of access modes; [1] is the SRAM's. 0x10 has no other known use than a write.
class Kermit::ArmRegbus : public Device {
public:
    explicit ArmRegbus(Kermit& k) : k_(k) {}
    const char* name() const override { return "SonyRegbus"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        words_only(k_.diag_, *this, offset, size);
        if (offset >= 0x10 || (offset & 3))
            psp_refuse(k_.diag_, "unknown register", name(), offset, "read");
        return k_.access_[offset / 4];
    }

    void write(Addr offset, unsigned size, std::uint32_t value) override {
        words_only(k_.diag_, *this, offset, size);
        if (offset > 0x10 || (offset & 3))
            psp_refuse(k_.diag_, "unknown register", name(), offset, "write");
        if (offset == 4 && value != 0 && value != 4 && value != 10)
            psp_refuse(k_.diag_, "unknown value", name(), offset, "an access mode of the SRAM");
        k_.access_[offset / 4] = value;
    }

private:
    Kermit& k_;
};

// 0x120 + 4n is bank n (the PSP has the first four); 0x200, 0x204 stop ports, on which
// nothing is ever on its way (0x208, 0x20C).
class Kermit::ArmGrab : public Device {
public:
    explicit ArmGrab(Kermit& k) : k_(k) {}
    const char* name() const override { return "Grab, secure page"; }

    std::uint32_t read(Addr offset, unsigned size) override {
        words_only(k_.diag_, *this, offset, size);
        if (offset >= 0x120 && offset < 0x140 && !(offset & 3)) {
            const unsigned n = (offset - 0x120) / 4;
            return n < pspmap::banks ? k_.bus_.bank(n) : 0;
        }
        if (offset == 0x200 || offset == 0x204)
            return stop_[(offset - 0x200) / 4];
        if (offset == 0x208 || offset == 0x20C)
            return 0;
        psp_refuse(k_.diag_, "unknown register", name(), offset, "read");
    }

    void write(Addr offset, unsigned size, std::uint32_t value) override {
        words_only(k_.diag_, *this, offset, size);
        if (offset >= 0x120 && offset < 0x140 && !(offset & 3)) {
            const unsigned n = (offset - 0x120) / 4;
            if (n >= pspmap::banks) {
                if (value)
                    psp_refuse(k_.diag_, "unknown value", name(), offset, "a bank the PSP does not have");
                return;
            }
            k_.bus_.set_bank(n, value);
            k_.cpu_->invalidate_code(pspmap::main, std::uint64_t{pspmap::banks} * pspmap::bank_size);
        } else if (offset == 0x200 || offset == 0x204) {
            stop_[(offset - 0x200) / 4] = value;
        } else {
            psp_refuse(k_.diag_, "unknown register", name(), offset, "write");
        }
    }

private:
    Kermit& k_;
    std::array<std::uint32_t, 2> stop_ = {};
};

// ---------------------------------------------------------------- the graphics engine

// Its registers. What the engine will not guess at is a named stop of the run, as for any
// other device; it says so by an exception of its own, which must not go further than here.
class Kermit::GeRegisters : public Device {
public:
    explicit GeRegisters(Kermit& k) : k_(k) {}
    const char* name() const override { return "GE"; }

    std::uint32_t read(Addr offset, unsigned size) override { return k_.ge_->read(offset, size); }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        try {
            k_.ge_->write(offset, size, value);
        } catch (const GeUnknown& e) {
            k_.diag_.stop("graphics engine", e.what());
            throw UnmappedOffset("GE", offset);
        }
    }
    void reset() override { k_.ge_->reset(); }

private:
    Kermit& k_;
};

// ---------------------------------------------------------------- the whole

Kermit::Kermit(Scheduler& scheduler, Diagnostics& diag, std::shared_ptr<Ram> edram,
               std::vector<PspBus::Memory> memory)
    : scheduler_(scheduler),
      diag_(diag),
      bus_(std::move(edram), memory, diag),
      cpu_(std::make_unique<Allegrex>(bus_.bus(), diag)),
      dma_engine_(bus_, diag),
      interrupts_(std::make_shared<PspInterrupts>(diag)),
      sysreg_(std::make_shared<PspSysreg>(diag)),
      dividers_(std::make_shared<PspDividers>(diag)),
      dmacplus_(std::make_shared<PspDmacPlus>(dma_engine_, *interrupts_, diag)),
      lcdc_(std::make_shared<PspLcdc>(*this, *interrupts_, diag)),
      lcd_dma_(std::make_shared<PspLcdDma>(bus_, std::move(memory), diag)),
      arm_lines_(std::make_shared<ArmLines>(*this)),
      arm_sram_(std::make_shared<ArmSram>(*this)),
      arm_regbus_(std::make_shared<ArmRegbus>(*this)),
      arm_grab_(std::make_shared<ArmGrab>(*this)) {
    access_[1] = kAfterReset;

    interrupts_->on_output = [this](bool level) { cpu_->set_irq(0, level); };
    sysreg_->on_core_reset = [this] {
        cpu_->reset();
        cpu_->set_irq(0, interrupts_->output());
    };
    dividers_->on_change = [this] { update_clock(); };
    dma_engine_.on_written = [this](Addr at, std::uint64_t size) { cpu_->invalidate_code(at, size); };
    lcdc_->on_vblank = [this] { lcd_dma_->capture(dmacplus_->frame()); };
    lcd_dma_->on_picture = [this] {
        if (on_picture)
            on_picture();
    };

    bus_.add_device(pspmap::protection, 0x4C, psp_protection());
    bus_.add_device(pspmap::sysreg, 0x100, sysreg_);
    bus_.add_device(pspmap::dividers, 0x8, dividers_);
    bus_.add_device(pspmap::interrupts, 0x30, interrupts_);
    bus_.add_device(pspmap::lines, 0x24, std::make_shared<Lines>(*this));
    bus_.add_device(pspmap::timers, 0x140, std::make_shared<PspTimers>(*this, *interrupts_, diag));
    bus_.add_device(pspmap::system_time, 0x14, std::make_shared<PspSystemTime>(*this, *interrupts_, diag));
    bus_.add_device(pspmap::dmacplus, 0x200, dmacplus_);
    bus_.add_device(pspmap::dmac0, 0x200,
                    std::make_shared<PspDmac>(dma_engine_, *interrupts_, pspirq::dmac0, "PSP DMA 0", diag));
    bus_.add_device(pspmap::dmac1, 0x200,
                    std::make_shared<PspDmac>(dma_engine_, *interrupts_, pspirq::dmac1, "PSP DMA 1", diag));
    bus_.add_device(pspmap::memory_control, 0x44, std::make_shared<PspMemoryControl>());
    bus_.add_device(pspmap::lcdc, 0x204, lcdc_);
    bus_.add_device(pspmap::line_timer, 0x28,
                    std::make_shared<PspLineTimer>(*lcdc_, [this] { return sysreg_->timer_source(1); }, diag));
    ge_ = std::make_unique<Ge>(bus_.bus(), scheduler_, [this] { return now(); });
    ge_->on_interrupt = [this](bool level) { interrupts_->set(pspirq::ge, level); };
    ge_->on_alarm_set = [this] {
        if (in_slice_)
            cpu_->end_run();  // the slice was measured without it
    };
    bus_.add_device(pspmap::ge, 0x1000, std::make_shared<GeRegisters>(*this));
    bus_.add_device(pspmap::ge_edram, 0x1000, ge_->edram_control());
    kirk_ = std::make_shared<Kirk>(
        bus_.bus(), [this](bool level) { interrupts_->set(pspirq::kirk, level); }, KeyStore{}, Bytes{}, diag);
    bus_.add_device(pspmap::kirk, Kirk::kSize, kirk_);
    update_clock();
}

// ---------------------------------------------------------------- the lines

void Kermit::update_lines() { interrupts_->set(pspirq::lines, (pending_ & enabled_) != 0); }

// A raise of a line that is not let through is lost, as is one while the PSP is in reset.
void Kermit::arm_raise(unsigned line) {
    if (reset_ || !let_through_[line])
        return;
    pending_ |= 1u << line;
    update_lines();
    work();
}

void Kermit::psp_raise(unsigned line) {
    if (on_arm_interrupt)
        on_arm_interrupt(line);
    if (in_slice_)
        cpu_->end_run();  // the other side may want to answer
}

// ---------------------------------------------------------------- power and time

void Kermit::set_reset(bool held) {
    if (held && !reset_) {
        bus_.reset_devices();
        fresh_ = true;
    }
    reset_ = held;
    start_if_let_go();
}

void Kermit::work() {
    if (on_work && running())
        on_work();
}

void Kermit::set_hold(bool held) {
    if (held == hold_)
        return;
    hold_ = held;
    start_if_let_go();
    if (running()) {
        accounted_ = scheduler_.now();  // a core that stood still counted nothing
        work();
    }
}

void Kermit::start_if_let_go() {
    if (!running() || !fresh_)
        return;
    cpu_->reset();
    cpu_->set_irq(0, interrupts_->output());
    fresh_ = false;
    accounted_ = scheduler_.now();
    work();
}

void Kermit::set_compat_clock(std::uint64_t hz) {
    compat_hz_ = hz;
    update_clock();
}

void Kermit::update_clock() {
    // What has run so far ran at the old clock.
    if (in_slice_) {
        slice_from_ = now();
        slice_cycles_ = cpu_->cycles();
        cpu_->end_run();
    }
    cpu_->set_clock_hz(std::max<std::uint64_t>(1, compat_hz_ * dividers_->num() / dividers_->den()));
}

Picoseconds Kermit::now() const {
    if (!in_slice_)
        return scheduler_.now();
    return slice_from_ + (cpu_->cycles() - slice_cycles_) * kPsPerSecond / cpu_->clock_hz();
}

std::uint64_t Kermit::at(Picoseconds when, std::function<void()> fn) {
    const Picoseconds base = scheduler_.now();
    const std::uint64_t id = scheduler_.schedule(when > base ? when - base : 0, [fn = std::move(fn)] {
        try {
            fn();
        } catch (const UnmappedOffset&) {
            // A device refused outside an access; the diagnostics have the reason.
        }
    });
    if (in_slice_)
        cpu_->end_run();  // the slice was measured without it
    return id;
}

void Kermit::catch_up(Picoseconds to) {
    if (to <= accounted_)
        return;
    // In two parts, so that a long sleep does not overflow.
    const Picoseconds idle = to - accounted_, ms = kPsPerSecond / 1000;
    const std::uint64_t per_ms = cpu_->clock_hz() / 1000;
    cpu_->pass(idle / ms * per_ms + idle % ms * per_ms / ms);
    accounted_ = to;
}

Kermit::Slice Kermit::run_core(Picoseconds from, std::uint64_t max_cycles) {
    const Picoseconds start = std::max(from, scheduler_.now());
    if (!running())
        return {0, start - from, StopReason::Sleep};
    catch_up(start);
    slice_from_ = start;
    slice_cycles_ = cpu_->cycles();
    in_slice_ = true;
    RunResult result;
    try {
        result = cpu_->run(max_cycles);
    } catch (...) {
        in_slice_ = false;
        throw;
    }
    accounted_ = now();
    in_slice_ = false;
    return {result.cycles, accounted_ - from, result.reason};
}

void Kermit::run(Picoseconds time) {
    const Picoseconds end = scheduler_.now() + time;
    while (scheduler_.now() < end && !diag_.stopped()) {
        Picoseconds slice = std::min({end - scheduler_.now(), scheduler_.until_next_event(), kLongestSlice});
        if (slice && running() && !cpu_->stays_asleep()) {
            const std::uint64_t cycles = (slice * cpu_->clock_hz() + kPsPerSecond - 1) / kPsPerSecond;
            const Slice ran = run_core(scheduler_.now(), cycles);
            if (ran.reason != StopReason::Sleep)
                slice = ran.time;
        }
        scheduler_.advance(slice);
    }
}

}  // namespace vitaemu
