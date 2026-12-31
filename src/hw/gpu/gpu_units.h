// The GPU as its microkernel sees it, which runs here: the registers, the events that start its tasks
// and the units that it sets to work. docs/hardware/gpu.md (The microkernel).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/bus.h"
#include "core/scheduler.h"
#include "hw/gpu/event_core.h"
#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/gpu_parts.h"
#include "hw/gpu/page_lists.h"
#include "hw/gpu/renderer.h"

namespace vitaemu {

class GpuUnits final : private EventCore::World {
public:
    GpuUnits(Bus& bus, Scheduler& scheduler, GpuParts& parts, Renderer& renderer, std::function<Picoseconds()> now);
    ~GpuUnits() override { reset(); }
    GpuUnits(const GpuUnits&) = delete;
    GpuUnits& operator=(const GpuUnits&) = delete;
    GpuUnits(GpuUnits&&) = delete;
    GpuUnits& operator=(GpuUnits&&) = delete;

    void reset();
    // Memory that is not there. Who asked for it waits for good: one of the parts, or the microkernel, and then all.
    // The registers tell of it, and only a reset ends it; for the microkernel a start does so too.
    void fault(const GpuFault& fault, GpuPart part);
    void fault(const GpuFault& fault);
    void set_clock(std::uint64_t hz);

    // The driver's side. Writing may run the microkernel: throws GpuUnknown then, and GpuFault for a fault of its own.
    std::uint32_t read(Addr offset) const;
    void write(Addr offset, std::uint32_t value);
    bool interrupt() const;

    std::function<void(const std::string&)> on_event = [](const std::string&) {};  // for the log
    // Something that ends later went wrong, or something has changed: whoever holds this is to look
    std::function<void(std::function<void()> work)> on_later = [](const std::function<void()>& work) { work(); };

    std::uint64_t instructions() const { return instructions_; }

private:
    std::uint32_t read_register(std::uint32_t offset) override;
    void write_register(std::uint32_t offset, std::uint32_t value) override;
    std::uint32_t word(std::uint32_t at) override;
    void set_word(std::uint32_t at, std::uint32_t value) override;
    std::uint64_t instruction(std::uint32_t at) override;
    const std::uint8_t* code(std::uint32_t at) override { return view().page(at) + at % GpuView::kPage; }
    bool timed(std::uint32_t offset) const override;

    void drop_work();    // whatever was begun, or was to come
    void reset_units();  // but for most of the registers
    template <typename Work>
    void attempt(GpuPart part, const Work& work);           // begins what a part does, or finds that it cannot
    void note(const GpuFault& fault);                       // in the registers for it
    std::uint32_t looked_into(Addr bank) const;             // what a register shows that looks into a core
    void raise(std::uint32_t first, std::uint32_t second);  // events, by their bits in the two words of the PDS
    void run();                                             // the microkernel, as far as its time has come
    bool more() const { return core_.stopped() || waiting_ || !copy_.empty(); }  // for it to do
    bool works() const { return hung_ || more() || now_() < free_; }
    Picoseconds time() const;  // for the instruction at hand
    // Of the run at hand, or the last one: how long it waited until the pixels' tasks let the microkernel's go on
    Picoseconds held() const { return static_cast<Picoseconds>(core_.waited() * holds_) * clock(); }
    void answer(Addr status, std::uint32_t bit);  // in a little while
    void take_answers();                          // those that have come
    Picoseconds clock() const { return 1'000'000'000'000 / hz_; }
    std::uint64_t spent() const;  // clocks since the event that led to what is done now, without such waits
    void set_timer(std::uint32_t value);
    void timer();
    bool work(std::uint32_t offset, std::uint32_t value);  // what a write of the microkernel's sets off; false: nothing
    bool work_on_memory(std::uint32_t offset, std::uint32_t value);  // the same for geometry memory
    void show_lists();                                               // in the registers that tell of them
    void draw_geometry();
    void go_on();        // with the geometry, as far as there is memory for it
    bool page_for_it();  // takes the next page that it needs
    void out_of_memory();
    void draw_picture();
    void copy();
    CodeBases code_bases() const;
    // The end of what a part did: bits of a status, and an event
    void begin(GpuPart part, const GpuWork& work, Addr status, std::uint32_t bits, std::uint32_t event);
    std::uint32_t progress(GpuPart part) const;  // something that changes while it works
    std::uint32_t tasks() const;                 // of the shader cores: two bits for each that say what it does
    static constexpr Addr of_core(Addr offset, unsigned core) { return offset + 0x4000 * (core + 2); }
    std::uint32_t& reg(Addr offset) { return regs_[offset / 4]; }
    std::uint32_t reg(Addr offset) const { return regs_[offset / 4]; }
    Addr directory(unsigned which) const;  // of its number in the registers of the memory unit
    GpuView& view();
    void forget_pages();

    Bus& bus_;
    Scheduler& scheduler_;
    GpuParts& parts_;
    Renderer& renderer_;
    std::function<Picoseconds()> now_;
    EventCore core_{*this};
    std::vector<std::uint32_t> regs_;
    std::vector<bool> known_;  // the registers that something is known of
    bool faulted_ = false;     // since the last reset: the driver saves all registers then, whatever they are
    // As the microkernel sees the memory. Like the chip it goes by the pages that it has found until it
    // is told that the tables have changed.
    std::vector<std::unique_ptr<GpuView>> views_;  // one for each directory
    GpuView* view_ = nullptr;                      // the one that it uses now
    const std::uint8_t* code_ = nullptr;           // the page with the last instruction, and its number
    std::uint32_t code_page_ = 0;
    std::array<std::uint32_t, 2> pending_{};  // what has happened, and whether that is still to be told
    bool waiting_ = false;
    std::uint64_t kicks_ = 0;  // the driver's events that no task has been told of: each is told on its own
    struct Coming {
        Picoseconds at;
        Addr status;
        std::uint32_t bit;
    };
    std::vector<Coming> answers_;
    std::vector<std::uint32_t> copy_;  // what the unit that copies was told so far
    bool fresh_ = false;               // the next geometry is the first of its scene
    PageLists lists_;
    // The geometry that is being made, and how far it is
    struct Making {
        Addr directory = 0;
        std::uint32_t target = 0;
        std::vector<Renderer::Page> pages;  // that it needs, and how many of them it has
        std::size_t has = 0;
        std::uint64_t clocks = 0, done = 0;
        double tasks = 0;    // for each of these clocks
        bool waits = false;  // for memory
        bool is(Addr from, std::uint32_t name) const { return from == directory && name == target; }
    } making_;
    bool running_ = false, inside_ = false, hung_ = false;
    std::uint64_t hz_ = 111'000'000, timer_ = 0, events_ = 0, instructions_ = 0;
    // When the microkernel has done what it did so far, when the event came that it is at work on, and, if there
    // is more to do, the scheduler's event for it
    Picoseconds free_ = 0, began_ = 0;
    double holds_ = 0;      // clocks for which each of its waits lasts longer in this run (GpuParts::holds)
    Picoseconds held_ = 0;  // how long that was in the event's runs before this one
    bool runs_ = false;     // an instruction is at hand
    std::uint64_t next_ = 0;
};

}  // namespace vitaemu
