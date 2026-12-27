// The processor for the GPU's own control program, the microkernel: the tasks that events start on the
// first shader core. They work with whole numbers, for one instance, and reach the GPU's registers.
// docs/hardware/gpu.md (The microkernel).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/pds.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

class EventTranslator;

class EventCore {
public:
    // What the tasks reach. Registers by the byte that they start at.
    struct World {
        virtual ~World() = default;
        virtual std::uint32_t read_register(std::uint32_t offset) = 0;
        virtual void write_register(std::uint32_t offset, std::uint32_t value) = 0;
        virtual std::uint32_t word(std::uint32_t at) = 0;
        virtual void set_word(std::uint32_t at, std::uint32_t value) = 0;
        // Whether a write of this register does something that others see at once: then all that was done
        // before it is to have taken its time
        virtual bool timed(std::uint32_t offset) const { return offset == ~0u; }
        // Two words, the first one below: an instruction
        virtual std::uint64_t instruction(std::uint32_t at) { return word(at) | std::uint64_t{word(at + 4)} << 32; }
        // Where that is in this PC's memory, with the rest of its page of 4 KiB behind it. nullptr, or a
        // GpuFault: nowhere, and so nothing there is translated.
        virtual const std::uint8_t* code(std::uint32_t /*unused*/) { return nullptr; }
    };

    explicit EventCore(World& world);
    ~EventCore();
    void reset();

    // Whether the program is translated for the PC where that is possible, or interpreted.
    static inline bool translated_by_default = true;
    void translated(bool on);                                          // between two runs
    EventTranslator* translator() const { return translator_.get(); }  // nullptr: nothing has been translated

    // Where the code is: the bases that shaders have too, and the instruction, counted from its task's
    // base, at which a task goes on that asks to change what only this routine may.
    void set_code(const CodeBases& bases, std::uint32_t supervisor) {
        bases_ = bases;
        supervisor_ = supervisor;
    }

    // Something happened: a PDS program with so many rows of data looks at the two words that say what,
    // and starts a task.
    void event(std::uint32_t program, unsigned rows, std::array<std::uint32_t, 2> events, unsigned pipe = 0,
               bool shared = false);
    // The tasks go on until each has ended or waits for a lock that nobody will give back; but not for more
    // instructions than these, nor past a write that is timed, unless it comes first. How many instructions
    // that took. Throws GpuUnknown for whatever is not known, and for a task that goes on and on.
    std::uint64_t run(std::uint64_t most = UINT64_MAX);
    std::uint64_t done() const { return done_; }  // of the run at hand
    bool stopped() const { return stopped_; }     // before all was done
    bool parked() const { return !tasks_.empty(); }

    // What all tasks of a pipe share, and what stays from one to the next
    std::uint32_t& shared(unsigned n, unsigned pipe = 0) { return shared_[pipe & 1][n & 127]; }

private:
    friend class EventTranslator;
    friend class EventWriter;
    friend struct EventCoreLook;  // the tests, which compare all that it holds
    struct Task {
        std::array<std::uint32_t, 128> temporary{}, primary{};
        std::array<std::uint32_t, 2> index{};
        std::array<std::int8_t, 4> step{0, 0, 0, 1};  // of the target and three sources, when an instruction repeats
        std::array<bool, 4> predicate{};
        std::uint32_t base = 0, at = 0, link = 0;  // the code's address; the others count instructions
        unsigned pipe = 0;
        bool shares = false;  // it was started to fill what is shared: that and its own registers change places
        bool waits = false, ended = false;
    };
    enum class Bank : std::uint8_t { Temporary, Output, Primary, Shared, Number };
    struct Operand {
        Bank bank;
        std::uint32_t n;
    };

    bool step(Task& task);  // false: another one's turn
    [[noreturn]] static void unknown(const Task& task, std::uint32_t high, std::uint32_t low, const char* what = "");
    std::uint32_t& reg(Task& task, const Operand& o, int more = 0);
    std::uint32_t value(Task& task, const Operand& o, int more = 0);

    World& world_;
    CodeBases bases_{};
    std::uint32_t supervisor_ = 0;
    std::array<std::array<std::uint32_t, 128>, 2> shared_{};
    std::array<bool, 16> locks_{};  // which are taken
    std::deque<Task> tasks_;
    // Whose turn it is, how much of that is over, and whether any did something since the first one's
    std::size_t turn_of_ = 0;
    unsigned turn_ = 0;
    bool any_ = false;
    std::uint64_t done_ = 0, all_ = 0;      // all_: since the last event
    bool stopped_ = false, early_ = false;  // early_: the instruction was not done, for its time has not come
    bool translated_ = translated_by_default;
    std::unique_ptr<EventTranslator> translator_;
};

// What a PDS program does that events start: it computes with the two words of events and branches.
struct EventStart {
    struct Give {
        std::uint32_t reg, value;
    };
    std::vector<Give> given;
    std::vector<PdsLoad> loads;
    std::uint32_t shader = 0;
    bool starts = false;
};
EventStart read_event_program(EventCore::World& world, std::uint32_t at, unsigned rows,
                              std::array<std::uint32_t, 2> events);

}  // namespace vitaemu
