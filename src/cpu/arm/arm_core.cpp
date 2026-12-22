#include "cpu/arm/arm_core.h"

#include <cstdio>
#include <deque>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _MSC_VER
// Unicorn's platform.h defines a static usleep this file does not call. The warning
// is given at the end of the file, so it cannot be scoped to the include.
#pragma warning(disable : 4505)
#endif
#include <unicorn/unicorn.h>

namespace vitaemu {

namespace {

constexpr std::uint64_t kPage = 0x1000, kSpaceEnd = 0x1'0000'0000ull;
constexpr std::uint32_t kCpsrThumb = 0x20;

std::string hex8(std::uint32_t value) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", value);
    return buf;
}

// A failure of Unicorn's own API: a bug here, not something the guest did.
void must(uc_err err, const char* what) {
    if (err != UC_ERR_OK)
        throw std::runtime_error(std::string("unicorn: ") + what + ": " + uc_strerror(err));
}

int reg_id(unsigned n) {
    if (n > 15)
        throw std::logic_error("ARM register number above 15");
    return n < 13 ? UC_ARM_REG_R0 + static_cast<int>(n) : n == 13 ? UC_ARM_REG_SP : n == 14 ? UC_ARM_REG_LR : UC_ARM_REG_PC;
}

}  // namespace

struct ArmCore::Impl {
    struct RamRange {
        Addr base = 0;
        std::uint8_t* host = nullptr;
        std::uint64_t size = 0;
    };
    // A stretch of the address space that is not RAM: accesses to it go to the bus.
    struct Gap {
        Impl* self = nullptr;
        Addr base = 0;
    };

    unsigned index;
    Bus& bus;
    Diagnostics& diag;
    uc_engine* uc = nullptr;
    std::vector<RamRange> ram;  // sorted by base
    std::deque<Gap> gaps;       // Unicorn holds pointers to these
    bool gaps_mapped = false;
    bool has_run = false;
    bool running = false;
    bool asleep = false;  // stopped at a wfi; an interrupt line wakes it
    bool line[2] = {};
    std::uint64_t instructions = 0;

    // The run in progress, or the last one.
    std::uint64_t budget = 0;
    std::uint64_t started = 0;   // instructions begun; the code hook counts them
    std::uint64_t reported = 0;  // how many Diagnostics has been told about
    std::uint32_t insn_pc = 0;   // the instruction being executed
    bool over_budget = false;    // the count was reached and a stop requested
    bool dead = false;           // the run cannot go on: nothing more counts or reaches the bus
    bool cut_short = false;      // ... because of a device access by the instruction at insn_pc
    bool bad_fetch = false;      // the core tried to execute at fetch_pc, which is not RAM
    std::uint32_t fetch_pc = 0;
    std::exception_ptr thrown;   // an exception from a device, held until Unicorn has returned

    Impl(unsigned index_, Bus& bus_, Diagnostics& diag_) : index(index_), bus(bus_), diag(diag_) { open(); }
    ~Impl() { close(); }

    void open() {
        must(uc_open(UC_ARCH_ARM, UC_MODE_ARM, &uc), "open");
        try {
            must(uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_A9), "CPU model");
            must(uc_vita_system(uc), "system mode");
            // No stop address: a run ends by its count, a sleep or a stop from here.
            must(uc_ctl_exits_enable(uc), "exits");
            uc_hook hook = 0;
            must(uc_hook_add(uc, &hook, UC_HOOK_CODE, reinterpret_cast<void*>(&on_instruction), this, 1, 0), "code hook");
            must(uc_hook_add(uc, &hook, UC_HOOK_MEM_FETCH_PROT | UC_HOOK_MEM_FETCH_UNMAPPED,
                             reinterpret_cast<void*>(&on_bad_fetch), this, 1, 0),
                 "fetch hook");
            for (const RamRange& r : ram)
                must(uc_mem_map_ptr(uc, r.base, r.size, UC_PROT_ALL, r.host), "map RAM");
            for (int n = 0; n < 2; n++)
                if (line[n])
                    must(uc_vita_set_line(uc, n, 1), "interrupt line");
        } catch (...) {
            close();
            throw;
        }
    }

    void close() {
        if (uc)
            uc_close(uc);
        uc = nullptr;
        gaps.clear();
        gaps_mapped = false;
        asleep = false;
    }

    // Everything between the RAM ranges becomes a region whose accesses call back here.
    void map_gaps() {
        std::uint64_t at = 0;
        const auto gap = [&](std::uint64_t end) {
            if (end > at) {
                gaps.push_back(Gap{this, static_cast<Addr>(at)});
                must(uc_mmio_map(uc, at, end - at, &on_read, &gaps.back(), &on_write, &gaps.back()), "map bus range");
            }
        };
        for (const RamRange& r : ram) {
            gap(r.base);
            at = r.base + r.size;
        }
        gap(kSpaceEnd);
        gaps_mapped = true;
    }

    std::uint32_t read_reg(int id) const {
        std::uint32_t value = 0;
        must(uc_reg_read(uc, id, &value), "read register");
        return value;
    }
    void write_reg(int id, std::uint32_t value) { must(uc_reg_write(uc, id, &value), "write register"); }

    // How Unicorn stops, which the code below depends on. A stop request is honoured
    // before the next instruction, or right after the memory access during which it was
    // made: that instruction is then abandoned half done, with the program counter on
    // it. The exception is a Thumb `it` with its block, which Unicorn runs as one
    // piece: there it cancels the request each time it announces an instruction, and
    // the request has to be made again until the block is over.
    void die() {
        dead = true;
        uc_emu_stop(uc);
    }
    // A stop from inside a device access.
    void cut() {
        cut_short = true;
        die();
    }

    // Unicorn calls this before each instruction, with its own program counter already
    // on it. An instruction announced past the count is counted all the same, because
    // inside an IT block it will run; run() takes the last one back if the stop held.
    static void on_instruction(uc_engine*, std::uint64_t address, std::uint32_t, void* user) {
        Impl& s = *static_cast<Impl*>(user);
        if (s.dead) {
            uc_emu_stop(s.uc);
            return;
        }
        if (s.started >= s.budget) {
            s.over_budget = true;
            uc_emu_stop(s.uc);
        }
        ++s.started;
        s.insn_pc = static_cast<std::uint32_t>(address);
    }

    void fault(const BusFault& f, std::uint32_t at) {
        const char* what = f.access == Access::Read ? "read" : f.access == Access::Write ? "write" : "fetch";
        diag.stop("bus fault", at,
                  "core " + std::to_string(index) + ": " + what + " of " + std::to_string(f.size) + " bytes at " +
                      hex8(f.addr) + " (" + bus.region_name(f.addr) + ")");
    }

    // Before a device access: the instructions completed so far are counted, so the
    // access is seen in its place, and the bus and the report learn where the core is.
    void before_access() {
        const std::uint64_t completed = started ? started - 1 : 0;  // all but the one making the access
        if (completed > reported) {
            diag.note_instructions(completed - reported);
            reported = completed;
        }
        bus.set_pc(insn_pc);
        diag.set_pc(insn_pc);
    }

    std::uint32_t bus_read(Addr addr, unsigned size) {
        std::uint32_t value = 0;
        if (dead)
            return value;  // the run has stopped; Unicorn is finishing an instruction or an IT block
        try {
            before_access();
            BusFault f;
            if (!diag.stopped() && !bus.read(addr, size, value, &f))
                fault(f, insn_pc);
            if (diag.stopped())  // the fault, a device that stops the run itself, or a stuck wait
                cut();
        } catch (...) {
            thrown = std::current_exception();
            cut();
        }
        return value;
    }

    void bus_write(Addr addr, unsigned size, std::uint32_t value) {
        if (dead)
            return;
        try {
            before_access();
            BusFault f;
            if (!diag.stopped() && !bus.write(addr, size, value, &f))
                fault(f, insn_pc);
            if (diag.stopped())  // the fault, a device that stops the run itself, or a stuck wait
                cut();
        } catch (...) {
            thrown = std::current_exception();
            cut();
        }
    }

    // These three are called from Unicorn's C and generated code: no exception may
    // leave them.
    static std::uint64_t on_read(uc_engine*, std::uint64_t offset, unsigned size, void* user) {
        const Gap& g = *static_cast<const Gap*>(user);
        return g.self->bus_read(g.base + static_cast<Addr>(offset), size);
    }
    static void on_write(uc_engine*, std::uint64_t offset, unsigned size, std::uint64_t value, void* user) {
        const Gap& g = *static_cast<const Gap*>(user);
        g.self->bus_write(g.base + static_cast<Addr>(offset), size, static_cast<std::uint32_t>(value));
    }
    // Code is fetched only from RAM given to map_ram: anywhere else is a stop, at the
    // address the core tried to execute. The instruction there never began.
    static bool on_bad_fetch(uc_engine*, uc_mem_type, std::uint64_t address, int size, std::int64_t, void* user) {
        Impl& s = *static_cast<Impl*>(user);
        if (!s.dead) {
            try {
                s.bad_fetch = true;
                s.fetch_pc = static_cast<Addr>(address);
                s.die();
                s.fault(BusFault{s.fetch_pc, static_cast<unsigned>(size), Access::Execute}, s.fetch_pc);
            } catch (...) {
                s.thrown = std::current_exception();
            }
        }
        return false;
    }

    RunResult run(std::uint64_t max_instructions) {
        if (diag.stopped())
            return RunResult{0, StopReason::Fault};
        if (max_instructions == 0)
            return RunResult{0, StopReason::Budget};
        if (asleep) {
            if (!line[0] && !line[1])
                return RunResult{0, StopReason::Sleep};
            asleep = false;
        }
        if (!gaps_mapped)
            map_gaps();
        has_run = true;

        budget = max_instructions;
        started = reported = 0;
        over_budget = dead = cut_short = bad_fetch = false;
        thrown = nullptr;

        // Writing the program counter with bit 0 clear would force ARM state.
        const std::uint32_t thumb = (read_reg(UC_ARM_REG_CPSR) & kCpsrThumb) ? 1u : 0u;
        running = true;
        const uc_err err = uc_emu_start(uc, read_reg(UC_ARM_REG_PC) | thumb, 0, 0, 0);
        running = false;
        int halted = 0;
        must(uc_vita_halted(uc, &halted), "halted");

        std::uint64_t done = started;
        if (cut_short || bad_fetch) {
            // An instruction stopped in a device access is not counted. Either way the
            // program counter is left on the instruction that could not be done.
            if (cut_short)
                --done;
            const std::uint32_t at = cut_short ? insn_pc : fetch_pc;
            write_reg(UC_ARM_REG_PC, at | ((read_reg(UC_ARM_REG_CPSR) & kCpsrThumb) ? 1u : 0u));
        } else if (over_budget && read_reg(UC_ARM_REG_PC) == insn_pc) {
            // The stop held where it was asked for: that instruction did not run. (Asked
            // for inside an IT block it is cancelled, and asked for again at the next
            // instruction, so it never holds anywhere else.)
            --done;
        }
        instructions += done;
        if (done > reported)
            diag.note_instructions(done - reported);
        if (thrown)
            std::rethrow_exception(thrown);
        if (err != UC_ERR_OK && !diag.stopped())
            diag.stop("cpu error", read_reg(UC_ARM_REG_PC),
                      "core " + std::to_string(index) + ": the translator gave up: " + uc_strerror(err));

        if (diag.stopped())
            return RunResult{done, StopReason::Fault};
        if (halted) {
            // The core ran wfi (perhaps as the last instruction of the count). Unicorn
            // forgets the halt when it is started again, so it is remembered here.
            asleep = true;
            return RunResult{done, StopReason::Sleep};
        }
        if (over_budget)
            return RunResult{done, StopReason::Budget};
        // Unicorn has no other reason to return. If it finds one, that is not a sleep.
        diag.stop("cpu error", read_reg(UC_ARM_REG_PC),
                  "core " + std::to_string(index) + ": the translator stopped with nothing asking it to");
        return RunResult{done, StopReason::Fault};
    }
};

ArmCore::ArmCore(unsigned index, Bus& bus, Diagnostics& diag) : impl_(std::make_unique<Impl>(index, bus, diag)) {}
ArmCore::~ArmCore() = default;

void ArmCore::map_ram(Addr base, std::uint8_t* host, std::size_t size) {
    Impl& s = *impl_;
    if (s.has_run)
        throw std::logic_error("ArmCore::map_ram after the core has run");
    if (!host || size == 0 || base % kPage || size % kPage || std::uint64_t{base} + size > kSpaceEnd)
        throw std::logic_error("ArmCore::map_ram: not whole pages inside the address space");
    auto it = s.ram.begin();
    while (it != s.ram.end() && it->base < base)
        ++it;
    if ((it != s.ram.end() && std::uint64_t{base} + size > it->base) ||
        (it != s.ram.begin() && (it - 1)->base + (it - 1)->size > base))
        throw std::logic_error("ArmCore::map_ram: overlaps RAM already given");
    must(uc_mem_map_ptr(s.uc, base, size, UC_PROT_ALL, host), "map RAM");
    s.ram.insert(it, Impl::RamRange{base, host, size});
}

RunResult ArmCore::run(std::uint64_t max_instructions) { return impl_->run(max_instructions); }

void ArmCore::set_irq(unsigned line, bool level) {
    if (line > 1)
        throw std::logic_error("ArmCore::set_irq: line is 0 (IRQ) or 1 (FIQ)");
    impl_->line[line] = level;
    must(uc_vita_set_line(impl_->uc, static_cast<int>(line), level ? 1 : 0), "interrupt line");
}

// A cold reset. Unicorn has no reset of its own, so the instance is made again: its
// translations go with it; the RAM, the lines' levels and the count stay.
void ArmCore::reset() {
    if (impl_->running)
        throw std::logic_error("ArmCore::reset from inside its own run");
    impl_->close();
    impl_->open();
}

std::uint32_t ArmCore::pc() const { return impl_->read_reg(UC_ARM_REG_PC); }
std::uint32_t ArmCore::reg(unsigned n) const { return impl_->read_reg(reg_id(n)); }
void ArmCore::set_reg(unsigned n, std::uint32_t value) { impl_->write_reg(reg_id(n), value); }
std::uint32_t ArmCore::cpsr() const { return impl_->read_reg(UC_ARM_REG_CPSR); }
std::uint64_t ArmCore::instructions() const { return impl_->instructions; }
unsigned ArmCore::index() const { return impl_->index; }

}  // namespace vitaemu
