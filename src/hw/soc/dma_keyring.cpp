#include "hw/soc/dma_keyring.h"

#include <bit>

namespace vitaemu {

class DmaKeyring::ArmSide : public Device {
public:
    explicit ArmSide(DmaKeyring& ring) : ring_(ring) {}
    const char* name() const override { return ring_.name(); }
    std::uint32_t read(Addr offset, unsigned size) override { return ring_.read(offset, size); }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        // What the second one does is not known; the firmware writes all ones once.
        if (size == 4 && (offset == 0x400 || (offset == 0x404 && value == 0xFFFFFFFF))) {
            ring_.settings_[(offset - 0x400) / 4] = value;
        } else if (offset < kSlots * kSlotSize && (ring_.settings_[0] >> offset / kSlotSize & 1)) {
            ring_.write(offset, size, value);
        } else {
            throw UnmappedOffset(name(), offset);
        }
    }

private:
    DmaKeyring& ring_;
};

std::shared_ptr<Device> DmaKeyring::arm_side() { return std::make_shared<ArmSide>(*this); }

// Nothing here is known to be readable.
std::uint32_t DmaKeyring::read(Addr offset, unsigned /*size*/) { throw UnmappedOffset(name(), offset); }

void DmaKeyring::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset % 4 || offset >= kSlots * kSlotSize)
        throw UnmappedOffset(name(), offset);
    for (unsigned n = 0; n < 4; n++)
        slots_[offset / kSlotSize][offset % kSlotSize + n] = static_cast<std::uint8_t>(value >> 8 * n);
    filled_[offset / kSlotSize] |= 1u << offset % kSlotSize / 4;
}

void DmaKeyring::reset() {
    slots_ = {};
    filled_ = {};
    settings_[0] = settings_[1] = 0;
}

ByteSpan DmaKeyring::key(std::uint32_t slot) const {
    return slot < kSlots ? ByteSpan(slots_[slot]).first(4 * std::countr_one(filled_[slot])) : ByteSpan();
}

}  // namespace vitaemu
