// A function of the debug SDIO card, as the kit's ARM sees it: 64 KB of shared memory
// with mailboxes. The host of the card is the communication processor, which this block
// gives whole packets and takes them from. docs/hardware/debug-sdio.md.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>

#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

class DebugSdio : public Device {
public:
    static constexpr Addr kSize = 0x10000;
    // `function`: 0, with a channel for each core, or 1. std::out_of_range for more than 4.
    DebugSdio(unsigned function, unsigned channels, Diagnostics& diag);

    std::function<void(unsigned channel, const Bytes& packet)> on_message;  // from the kit, whole
    std::function<void(unsigned channel, bool level)> on_interrupt;

    // Towards the kit; it goes when what was sent before has been taken.
    void send(unsigned channel, Bytes packet);
    // What a DMA controller gives the FIFO at offset 0: whole blocks, so more than the
    // message may come.
    void fifo_write(ByteSpan data);
    // What a DMA controller takes from it: the next `size` bytes of the message that the kit
    // has asked for by DMA, and zeroes past its end. None, and a stop: there is no such message.
    std::optional<Bytes> fifo_read(std::size_t size);
    std::size_t waiting() const;  // messages the kit has not taken

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    enum class In { Nothing, Pieces, Fifo };                    // what of the kit's message is to come
    enum class Out { Nothing, Inline, Offered, Pieces, Fifo };  // where ours is
    struct Channel {
        std::uint32_t status = 0, control = 0;
        bool line = false;
        In in = In::Nothing;
        std::size_t left = 0;  // of the transfer
        Bytes packet;          // of the transfers so far
        Out out = Out::Nothing;
        std::size_t sent = 0;  // of the first in the queue
        std::deque<Bytes> queue;
    };
    bool storage(Addr offset, unsigned size) const;
    void mail(unsigned n, std::uint32_t bit);
    void descriptor(unsigned n);
    void take(unsigned n, ByteSpan bytes);
    void start_next(unsigned n);
    void next_piece(unsigned n);
    void set_status(unsigned n, std::uint32_t status);
    void stop(unsigned n, const std::string& why);

    const std::string name_;
    const bool has_fifo_;
    const unsigned channels_;
    Diagnostics& diag_;
    std::array<Channel, 4> channel_;
    Bytes memory_;
};

}  // namespace vitaemu
