// An eMMC card as second_loader uses one: identification, the switch to high speed
// and an 8-bit bus, and sector reads from a BlockDevice. Writes and every command
// outside the list are not modelled and stop the run. docs/hardware/sdif-emmc.md.
#pragma once

#include <array>
#include <cstdint>

#include "common/bytes.h"
#include "core/diagnostics.h"
#include "storage/block_device.h"

namespace vitaemu {

class EmmcCard {
public:
    EmmcCard(BlockDevice& device, Diagnostics& diag);

    enum class Kind { None, R1, R1b, R2, R3 };
    struct Reply {
        Kind kind = Kind::None;
        std::uint32_t word = 0;                // R1, R1b: card status. R3: the OCR
        std::array<std::uint8_t, 16> wide{};   // R2: the 128-bit register, byte k = bits 8k+7..8k
        Bytes data;                            // what the card then sends on the data lines
    };
    // False when the card does not answer: a command it does not accept in its present
    // state. A command that is not modelled at all stops the run and also returns false.
    bool command(unsigned index, std::uint32_t argument, Reply& reply);

    void power_on();  // back to the state before CMD0

    // Card states as the status word reports them (bits 12:9).
    enum class State { Idle = 0, Ready = 1, Identification = 2, Standby = 3, Transfer = 4 };
    State state() const { return state_; }
    std::uint8_t ext_csd(unsigned index) const { return ext_csd_.at(index); }

    static constexpr std::uint32_t kOcr = 0xC0FF8080;  // powered up, sector addressing

private:
    std::uint32_t status() const;
    bool stop(unsigned index, const std::string& why);

    BlockDevice& device_;
    Diagnostics& diag_;
    State state_ = State::Idle;
    std::uint16_t rca_ = 0;
    std::uint32_t block_count_ = 0;  // set by CMD23 for the next CMD18
    std::array<std::uint8_t, 16> cid_{}, csd_{};
    std::array<std::uint8_t, 512> ext_csd_{};
};

}  // namespace vitaemu
