// The PSP's Allegrex core (a MIPS with its own extensions): an interpreter that keeps what it
// has decoded, and a translator into the PC's own code (allegrex_translator.h) that uses what is kept. It sees one Bus
// of physical addresses; the segments of a MIPS address are its own business (the top three bits come off). Little of
// the Allegrex is documented: what is here from general knowledge is listed in the design, section 7.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>

#include "core/bus.h"
#include "core/cpu.h"
#include "core/diagnostics.h"
#include "cpu/allegrex/allegrex_caches.h"
#include "cpu/allegrex/vfpu.h"

namespace vitaemu {

class Allegrex;
class AllegrexClock;
class AllegrexTranslator;

// One row of the instruction table (allegrex_insn.inc). A word is this instruction when
// (word & mask) == match; no word is two instructions.
struct AllegrexInsn {
    std::uint32_t mask;
    std::uint32_t match;
    std::string_view name;
    void (*exec)(Allegrex& cpu, std::uint32_t op);
};
std::span<const AllegrexInsn> allegrex_table();
const AllegrexInsn* allegrex_decode(std::uint32_t op);  // nullptr: not an instruction we know

// Registers of coprocessor 0 that have a meaning here.
namespace c0 {
inline constexpr unsigned badvaddr = 8, count = 9, compare = 11, status = 12, cause = 13, epc = 14, prid = 15,
                          config = 16, syscall = 21, cpuid = 22, debug24 = 24, ebase = 25, taglo = 28, taghi = 29,
                          errorepc = 30;
}
namespace c0status {
inline constexpr std::uint32_t ie = 1u << 0, exl = 1u << 1, erl = 1u << 2, ksu = 3u << 3, user = 2u << 3, im = 0xFF00,
                               cu0 = 1u << 28, cu1 = 1u << 29, cu2 = 1u << 30;
}
namespace c0cause {
inline constexpr std::uint32_t code = 0x1Fu << 2, software = 0x300, ip = 0xFF00, timer = 1u << 15, ce = 3u << 28,
                               bd = 1u << 31;
}
// Exception codes.
namespace excode {
inline constexpr unsigned interrupt = 0, address_load = 4, address_store = 5, syscall = 8, breakpoint = 9,
                          reserved = 10, unusable = 11, overflow = 12, trap = 13, fpu = 15;
}

class Allegrex : public Cpu {
public:
    Allegrex(Bus& bus, Diagnostics& diagnostics);
    ~Allegrex() override;

    // Whether the program is translated for the PC where that is possible, or interpreted.
    static inline bool translated_by_default = true;
    void translated(bool on);
    AllegrexTranslator* translator() const { return translator_.get(); }  // nullptr: nothing has been translated

    std::uint32_t gpr[32] = {};
    std::uint32_t hi = 0, lo = 0;
    std::uint32_t fpr[32] = {};    // the FPU's registers, as bits
    std::uint32_t fcr31 = 0;       // its control and status register
    std::uint32_t cop0[32] = {};   // raw; read_cop0 and write_cop0 are what mfc0 and mtc0 do
    std::uint32_t ctrl0[32] = {};  // cfc0 and ctc0: plain words the kernel keeps things in
    VfpuState vfpu;

    RunResult run(std::uint64_t max_cycles) override;
    // Lines 0 to 5 are IP2 to IP7 of Cause; the core's timer shares IP7.
    void set_irq(unsigned line, bool level) override;
    void reset() override;
    std::uint32_t pc() const override { return pc_; }
    void set_pc(std::uint32_t pc);
    void nmi();
    void end_run() { exit_ = attention_ = true; }  // a device wants the machine to look: run returns
    // Time that passes while the core is not run: Count goes on.
    void pass(std::uint64_t cycles);

    // Code at [phys, phys + size) changed behind the core's back (DMA, the other processor).
    void invalidate_code(Addr phys, std::uint64_t size);
    // false: decode every instruction every time, as a check of the kept ones.
    void keep_code(bool on) { keep_ = on; }  // and nothing is translated then

    // The vector unit calculates as a PSP's does, to the bit (vfpu_exact.h); otherwise its results are rounded once.
    void exact_vectors(bool on);

    void set_clock_hz(std::uint64_t hz) { clock_hz_ = hz; }  // one cycle is one instruction, unless:
    // An instruction takes what this says, and the caches are there, with what is in them. The program is
    // interpreted then.
    void take_time(std::unique_ptr<AllegrexClock> clock);
    std::uint64_t clock_hz() const { return clock_hz_; }
    std::uint64_t instructions() const { return instructions_; }
    std::uint64_t cycles() const { return time_; }  // since the start, slept ones included
    bool sleeping() const { return sleeping_; }
    // Halted, and nothing of its own will end that: only a line can.
    bool stays_asleep() const {
        return sleeping_ && !(cop0[c0::cause] & cop0[c0::status] & c0cause::ip) && !(cop0[c0::status] & c0cause::timer);
    }

    std::uint32_t read_cop0(unsigned reg);
    void write_cop0(unsigned reg, std::uint32_t value);

    bool stop_on_reserved_instruction = true;

private:
    friend struct AllegrexOps;
    friend struct VfpuOps;
    friend class AllegrexTranslator;
    friend class AllegrexWriter;

    using Exec = void (*)(Allegrex&, std::uint32_t);
    struct Slot {
        Exec exec = nullptr;  // nullptr: not decoded yet
        std::uint32_t op = 0;
    };
    using Page = std::array<Slot, 1024>;

    static void decode(Slot& slot, std::uint32_t op);
    const Slot* fetch(std::uint32_t at);
    bool fetch_cached(std::uint32_t at, std::uint32_t& op);
    void step();
    unsigned clocks_of(std::uint32_t op);                 // of the instruction that has just run
    bool service(std::uint64_t end, StopReason& reason);  // false: the run ends
    void take_exception(unsigned code, std::uint32_t at, bool in_delay_slot, unsigned unit);
    void raise(unsigned code, unsigned unit = 0) { take_exception(code, cur_, delay_, unit); }
    void address_error(unsigned code, std::uint32_t vaddr);
    void stop(const char* kind, const std::string& detail);
    void reserved(std::uint32_t op);
    bool kernel() const;
    void update_mode();
    void arm_timer();
    void update_cause();
    // Makes a physical address of a virtual one; false after an address exception.
    bool translate(std::uint32_t vaddr, unsigned size, bool write, Addr& phys);
    std::uint8_t* cached(std::uint32_t vaddr, bool write);  // nullptr after a fault
    bool load(std::uint32_t vaddr, unsigned size, std::uint32_t& value);
    bool store(std::uint32_t vaddr, unsigned size, std::uint32_t value);
    void fault(const BusFault& f);
    void cache_op(unsigned kind, std::uint32_t vaddr);
    void branch(std::uint32_t target) {
        next_pc_ = target;
        branch_ = true;
    }
    void skip_delay_slot() {
        pc_ = next_pc_;
        next_pc_ += 4;
    }  // a "likely" branch not taken

    Bus& bus_;
    Diagnostics& diag_;
    std::uint32_t pc_ = 0;       // between instructions: the next one
    std::uint32_t next_pc_ = 4;  // and the one after it
    std::uint32_t cur_ = 0;      // the one being executed
    bool branch_ = false;        // the next instruction is a delay slot
    bool delay_ = false;         // the one being executed is
    bool ll_ = false;
    bool sleeping_ = false;
    bool faulted_ = false;
    bool exit_ = false;
    bool attention_ = true;  // something for service() before the next instruction
    bool user_ = false;
    std::uint32_t irq_lines_ = 0;
    bool timer_pending_ = false;
    std::uint64_t time_ = 0;          // cycles since the start, slept ones included
    std::uint64_t limit_ = 0;         // the time of the next look around
    std::uint64_t timer_at_ = 0;      // the time at which Count reaches Compare
    std::uint32_t count_offset_ = 0;  // Count is the time plus this
    std::uint64_t instructions_ = 0, reported_ = 0;
    std::uint64_t clock_hz_ = 333'000'000;

    bool keep_ = true;
    std::unordered_map<std::uint32_t, std::unique_ptr<Page>> pages_;  // by physical page
    Page* page_ = nullptr;                                            // of the last fetch
    std::uint32_t page_at_ = 1;                                       // its virtual address; 1: none

    bool exact_vectors_ = false;
    bool translate_ = translated_by_default;
    std::unique_ptr<AllegrexTranslator> translator_;
    std::unique_ptr<AllegrexClock> clock_;
    std::unique_ptr<AllegrexCaches> caches_;            // with the clock
    const AllegrexCaches::Bytes* code_line_ = nullptr;  // of the last fetch, and its address; nullptr: look again
    std::uint32_t code_line_at_ = 0;
    BusFault line_fault_;              // of the line that memory did not take or give
    std::uint64_t owed_ = 0;           // time that went over the end of a run, and is taken from the next
    std::uint64_t by_hand_until_ = 0;  // the time up to which translated code has too few cycles left
};

}  // namespace vitaemu
