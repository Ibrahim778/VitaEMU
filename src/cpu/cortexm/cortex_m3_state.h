// The processor's insides, shared by its execution and its system part.
#pragma once

#include <memory>
#include <vector>

#include "cpu/cortexm/cortex_m3.h"
#include "cpu/cortexm/cortex_m3_decode.h"

namespace vitaemu {

class CortexM3Translator;

namespace cm3 {
// SDIV and UDIV, and how many cycles they take.
std::uint32_t divide(std::uint32_t a, std::uint32_t b, bool with_sign, unsigned& cycles);
}  // namespace cm3

struct CortexM3::State {
    static constexpr unsigned kLines = 43;
    static constexpr unsigned kExceptions = 16 + kLines;
    static constexpr unsigned kSysTick = 15;
    static constexpr std::uint64_t kNever = UINT64_MAX;

    State(Memory flash_memory, Memory ram_memory, Bus& peripherals, Diagnostics& diagnostics);
    ~State();

    Memory flash, ram;
    Bus& bus;
    Diagnostics& diag;

    std::uint32_t r[16] = {};  // r[15] is only the PC as an operand reads it
    std::uint32_t pc = 0;      // of the instruction being executed, or of the next one
    std::uint32_t next = 0;    // where the one being executed goes on
    bool n = false, z = false, c = false, v = false;
    std::uint8_t itstate = 0;  // for the next instruction
    std::uint8_t it = 0;       // for the one being executed
    unsigned ipsr = 0;         // the exception being handled, 0 in a thread
    bool primask = false;
    unsigned cost = 0;  // cycles of the step being taken

    // A bit for each exception number.
    std::uint64_t enabled = 0, pending = 0, active = 0, level = 0;
    std::uint8_t priority[kExceptions] = {};
    std::uint32_t vtor = 0;
    unsigned prigroup = 0;
    bool sleepdeep = false;

    bool asleep = false, in_wfe = false, event = false;
    bool reset_request = false, exit = false;
    bool attention = true;  // an exception may be due

    // SysTick. While it runs, zero_at is the cycle at which the counter next comes to 0.
    bool tick_on = false, tick_int = false, tick_core = false, tick_flag = false;
    std::uint32_t tick_reload = 0, tick_value = 0;
    std::uint32_t tick_period = 0;  // the reload of the running count
    std::uint64_t zero_at = kNever;

    std::uint64_t now = 0;  // cycles
    std::uint64_t instructions = 0, reported = 0;

    std::vector<cm3::Insn> cache;  // one for each halfword of the flash
    bool translate = CortexM3::translated_by_default;
    std::unique_ptr<CortexM3Translator> translator;

    void reset();
    void stop(const char* kind, const std::string& detail);
    void tell();  // the diagnostics how far it has come

    // Data accesses. false: the run has stopped.
    bool read(std::uint32_t address, unsigned size, std::uint32_t& value);
    bool write(std::uint32_t address, unsigned size, std::uint32_t value);
    bool read_slow(std::uint32_t address, unsigned size, std::uint32_t& value);
    bool write_slow(std::uint32_t address, unsigned size, std::uint32_t value);
    bool system_read(std::uint32_t address, unsigned size, std::uint32_t& value);
    bool system_write(std::uint32_t address, unsigned size, std::uint32_t value);

    const cm3::Insn* fetch(cm3::Insn& spare);
    void unknown();  // stops the run
    void step();
    void execute(const cm3::Insn& i);
    bool may_branch();                  // false: the run has stopped
    void branch(std::uint32_t target);  // BranchWritePC
    void jump(std::uint32_t target);    // BXWritePC: interworking and exception return

    // Exceptions.
    unsigned group(unsigned priority_value) const { return priority_value & (0xFFu << (prigroup + 1)) & 0xFF; }
    unsigned running_priority() const;  // of what is active; 256 in a thread
    unsigned waiting() const;           // the most urgent pending and enabled one, or 0
    bool preempts(unsigned number) const { return number && group(priority[number]) < running_priority(); }
    void check_wake();
    void service();  // wakes, and takes an exception if one is due
    void stack_and_enter(unsigned number);
    void enter(unsigned number);
    void exception_return(std::uint32_t value);
    std::uint32_t xpsr() const;

    // SysTick.
    unsigned tick_shift() const { return tick_core ? 0 : 3; }  // the other clock is HCLK / 8
    std::uint32_t tick_count() const;
    void tick_arm(std::uint32_t value);
    void tick_expire();
};

}  // namespace vitaemu
