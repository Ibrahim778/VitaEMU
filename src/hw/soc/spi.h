// SPI port 0, the syscon's link, as second_loader drives it: two FIFOs of 16-bit
// words and their counts. With the syscon model a transfer happens at once when the
// request line (GPIO 0 pin 3) rises with the port enabled; the syscon's firmware clocks
// it byte by byte instead (swap). docs/hardware/syscon-model.md; docs/hardware/ernie.md.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>

#include "common/bytes.h"
#include "core/device.h"

namespace vitaemu {

class Spi : public Device {  // 0xE0A00000, size 0x100
public:
    const char* name() const override { return "spi0"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // The other end: given the bytes sent, returns the bytes to receive.
    std::function<Bytes(ByteSpan)> on_transfer;
    // Raised when the reply is in the receive FIFO, lowered when the request line drops.
    std::function<void(bool)> on_ready;
    // The request line. Rising with the port enabled runs the transfer.
    void request(bool level);

    // One byte each way, clocked by the other end: takes the next byte to send, 0xFF when
    // there is none, and keeps the one that came. Only with the port enabled.
    std::uint8_t swap(std::uint8_t received);
    bool enabled() const { return enable_ == 1; }

    std::uint64_t transfers() const { return transfers_; }

private:
    std::deque<std::uint8_t> tx_, rx_;
    std::uint32_t enable_ = 0, control_ = 0, mode_ = 0;
    bool request_ = false, ready_ = false;
    std::uint64_t transfers_ = 0;
};

}  // namespace vitaemu
