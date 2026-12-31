// The key slots of DMA controller 5, 32 of 0x20 bytes. What is in them comes back out only as
// the key of an operation. This device is the Cmep's side, which has the slots; the ARM's has
// two settings behind them as well, and only the slots that the first of these opens.
// docs/hardware/dmac.md.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include "common/bytes.h"
#include "core/device.h"

namespace vitaemu {

class DmaKeyring : public Device {
public:
    static constexpr unsigned kSlots = 32, kSlotSize = 0x20;

    const char* name() const override { return "dmac 5 keyring"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // The same slots as the ARM sees them; the ring must outlive it.
    std::shared_ptr<Device> arm_side();
    // As much of a slot, from its beginning, as was ever written: a short key leaves the rest
    // alone. Empty when there is no such slot.
    ByteSpan key(std::uint32_t slot) const;

private:
    class ArmSide;
    std::array<std::array<std::uint8_t, kSlotSize>, kSlots> slots_{};
    std::array<std::uint8_t, kSlots> filled_{};  // a bit for each word that was written
    std::uint32_t settings_[2] = {};             // a bit for each slot the non-secure world may use, and one not known
};

}  // namespace vitaemu
