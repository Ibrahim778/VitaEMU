// The SD host controller (SDIF) in front of the eMMC, to the extent second_loader
// drives it: commands and responses, PIO reads, ADMA2 reads, status bits that are
// cleared by writing ones. Everything finishes at once. docs/hardware/sdif-emmc.md.
#pragma once

#include <array>
#include <cstdint>
#include <deque>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/emmc/card.h"

namespace vitaemu {

class Sdif : public Device {  // 0xE0B00000 (the eMMC), 0xE0C00000, 0xE0C10000; size 0x100
public:
    // `name` is a literal: there are three of these.
    Sdif(Bus& bus, Diagnostics& diag, const char* name = "sdif0");
    void attach(EmmcCard* card) { card_ = card; }

    const char* name() const override { return name_; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    std::uint64_t commands_run() const { return commands_; }

private:
    void run_command(std::uint16_t command);
    bool adma_deliver(const Bytes& data);
    void fail(std::uint16_t error_bits);

    Bus& bus_;
    Diagnostics& diag_;
    const char* name_;
    EmmcCard* card_ = nullptr;

    std::uint16_t block_size_ = 0, block_count_ = 0, transfer_mode_ = 0;
    std::uint32_t argument_ = 0, adma_address_ = 0;
    std::array<std::uint32_t, 4> response_{};
    std::uint8_t host_control_ = 0, power_ = 0, timeout_ = 0;
    std::uint16_t clock_ = 0;
    std::uint16_t normal_status_ = 0, error_status_ = 0;
    std::array<std::uint16_t, 4> enables_{};  // 0x34, 0x36, 0x38, 0x3A
    std::deque<std::uint8_t> fifo_;           // PIO data the guest has yet to read
    std::size_t fifo_block_left_ = 0;         // bytes of the present block still in it
    std::uint64_t commands_ = 0;
};

}  // namespace vitaemu
