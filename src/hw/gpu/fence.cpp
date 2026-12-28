#include "hw/gpu/fence.h"

#include "common/numbers.h"
#include "hw/gpu/event_core.h"

namespace vitaemu {

namespace {
constexpr unsigned kCores = 4;

// What the program sees of the GPU. The registers are its own here, and not those of the units: it leaves them as they
// were, and until it has ended nobody else looks at them.
class Everywhere final : public EventCore::World {
public:
    explicit Everywhere(GpuView& memory) : memory_(memory) {}

    bool goes_on() const { return goes_on_; }

    std::uint32_t read_register(std::uint32_t offset) override {
        switch (offset) {
        case kArrived: return arrived_;
        case kStatus: return status_;
        case kStatus2: return status2_;
        default: throw GpuUnknown("a fence that reads register " + hex_number(offset));
        }
    }
    void write_register(std::uint32_t offset, std::uint32_t value) override {
        switch (offset) {
        case kArrived: arrived_ = value; break;
        // Memory always has here what was written to it, so that this is done at once
        case kWriteBack: status_ |= kWrittenBack; break;
        case kWriteBack2: status2_ |= kWrittenBack2; break;
        case kClear: status_ &= ~value; break;
        case kClear2: status2_ &= ~value; break;
        case kGoOn: goes_on_ = true; break;
        default: throw GpuUnknown("a fence that writes register " + hex_number(offset));
        }
    }
    std::uint32_t word(std::uint32_t at) override { return memory_.word(at); }
    void set_word(std::uint32_t at, std::uint32_t value) override { memory_.write(at, value, sizeof value); }

private:
    // A register of the first core for programs to tell each other something: here how many pipes have come
    static constexpr std::uint32_t kArrived = 0x8B7C;
    // Of every core: what its two caches hold goes to memory, and a bit of a status tells when it is there
    static constexpr std::uint32_t kWriteBack = 0x808, kWriteBack2 = 0x810;
    static constexpr std::uint32_t kStatus = 0x12C, kClear = 0x134, kStatus2 = 0x118, kClear2 = 0x114;
    static constexpr std::uint32_t kWrittenBack = 1u << 26, kWrittenBack2 = 1u << 7;
    static constexpr std::uint32_t kGoOn = 0x4390;  // the stream

    GpuView& memory_;
    std::uint32_t arrived_ = 0, status_ = 0, status2_ = 0;
    bool goes_on_ = false;
};
}  // namespace

std::uint64_t run_on_every_pipe(GpuView& memory, const CodeBases& bases, std::uint32_t at, unsigned rows) {
    constexpr unsigned kAll = kCores * UsseMachine::kPipes;
    Everywhere world(memory);
    EventCore core(world);
    core.translated(false);  // it is far too short for that
    core.set_code(bases, 0);
    for (unsigned n = 0; n < kAll; n++)
        core.event(at, rows, {});
    const std::uint64_t instructions = core.run();
    if (core.parked() || !world.goes_on())
        throw GpuUnknown("a fence that nothing comes past");
    return instructions / kAll * EventCore::kClocks;
}

}  // namespace vitaemu
