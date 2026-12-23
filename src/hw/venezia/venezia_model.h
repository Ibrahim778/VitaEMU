// Venezia, the media processor: its eight cores and what they run, by what the ARM sees of
// them. The firmware does not run: the calls that need none of its codecs are answered as
// it answers them, and any other stops the run. docs/hardware/venezia.md, STANDINS row 102.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"

namespace vitaemu {

class VeneziaModel : public Device {  // its doorbells: 0xE3106000, size 0x1000
public:
    static constexpr unsigned kSlots = 18;        // eight for calls, one for the system's, and the last two the VIP's
    static constexpr unsigned kSystemSlot = 8;

    // bus is where its shared RAM, at shared, and the memory of the calls are.
    VeneziaModel(Bus& bus, Addr shared, Diagnostics& diag);

    const char* name() const override { return "venezia"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // The reset line of its cores. Let go, they start the image and say that they are ready.
    void hold(bool held);
    // The doorbell of a slot, back to the ARM.
    std::function<void(unsigned slot, bool level)> on_interrupt;

private:
    // A heap of the firmware's kernel: free ranges by address.
    class Heap {
    public:
        Heap(Addr base, std::uint32_t size) : base_(base), size_(size) { reset(); }
        void reset() { free_ = {{base_, size_}}; }
        Addr allocate(std::uint32_t size);  // 0: no room
        bool release(Addr at, std::uint32_t size);

    private:
        Addr base_;
        std::uint32_t size_;
        std::map<Addr, std::uint32_t> free_;
    };

    void ring(unsigned slot, std::uint32_t value);
    std::optional<std::uint32_t> call(unsigned function, const std::array<std::uint32_t, 4>& arguments);
    std::optional<std::uint32_t> system_call(unsigned function);
    static std::uint32_t codec_memory(unsigned function, std::uint32_t argument);
    Heap* heap(std::uint32_t kind);
    std::uint32_t word(Addr at);
    void set_word(Addr at, std::uint32_t value);
    void clear(Addr at, std::uint32_t size);

    Bus& bus_;
    Addr shared_;
    Diagnostics& diag_;
    bool held_ = true, running_ = false;
    std::array<std::uint32_t, kSlots> back_{};
    std::array<Heap, 2> heaps_;
};

}  // namespace vitaemu
