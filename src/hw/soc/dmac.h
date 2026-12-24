// The ARM's DMA controllers: copy, fill, and for controller 5 random numbers. An operation
// is one set of registers, or a chain of tags in memory; controller 5 also has ciphers and
// hashes. An operation is done as it is started, unless
// a sound device asks for each piece: that one takes the time the sound takes.
// docs/hardware/dmac.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "crypto/crypto.h"
#include "hw/soc/dma_keyring.h"

namespace vitaemu {

class Dmac : public Device {
public:
    // Two channels, or sixteen: controller 4, whose interrupts are one for each four.
    // `random`: the generator of the controller that has one.
    // `now` is where the machine is inside its slice, which `scheduler` learns at the end.
    Dmac(unsigned number, Bus& bus, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now,
         Random* random = nullptr);
    ~Dmac() override;

    std::shared_ptr<const DmaKeyring> keys;                       // of the controller with ciphers: number 5

    std::function<void(unsigned line, bool level)> on_interrupt;  // 0 is the controller's first
    std::function<void()> on_alarm_set;                           // an event was scheduled
    // A device's FIFO at one address, fed by a tag whose target stays there; false: there
    // is none at this address.
    std::function<bool(Addr at, ByteSpan data)> on_fifo_write;
    // And one that a tag empties, whose source stays there; none: as above.
    std::function<std::optional<Bytes>(Addr at, std::size_t size)> on_fifo_read;
    // What memory gave a sound device, and when it began to play; said once it is over.
    std::function<void(Picoseconds from, ByteSpan samples)> on_sound;
    // A transfer from one sound device to another begins, and will last until then.
    std::function<void(Addr from, Addr to, Picoseconds began, Picoseconds ends)> on_sound_passes;
    // What a sound device recorded since then, asked for once it is over; none: silence.
    std::function<Bytes(Addr from, Picoseconds began, std::size_t size)> on_sound_taken;

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    // The first 0x20 bytes of a channel are laid out as a tag in memory is.
    struct Tag {
        std::uint32_t src = 0, dst = 0, length = 0, command = 0, key = 0, iv = 0, block = 0, next = 0;
    };
    struct Channel {
        Tag tag;
        std::uint32_t coherency = 0, iv_coherency = 0, fill = 0, current = 0, interrupt = 0;
        std::uint64_t event = 0;               // not 0: busy, with a tag that takes its time
        Picoseconds ends = 0;                  // when that one is done
        std::array<std::uint8_t, 0x40> external_key{};
    };
    bool run(Channel& channel, const Tag& tag);
    bool fifo(const Tag& tag);
    bool from_fifo(const Tag& tag);
    bool cipher(const Channel& channel, const Tag& tag);
    bool hash(const Channel& channel, const Tag& tag);
    ByteSpan key(const Channel& channel, const Tag& tag) const;
    bool put(const Tag& tag, Addr at, ByteSpan data);
    bool done(Channel& channel, const Tag& tag);
    bool paced(const Tag& tag);
    bool sound(const Tag& tag, Picoseconds began);
    void start(Channel& channel, const Tag& tag);
    void chain(Channel& channel, std::uint32_t first);
    void cancel(Channel& channel);
    void stop(const Tag& tag, const char* why);
    void lines();

    const std::string name_;
    Bus& bus_;
    Diagnostics& diag_;
    Scheduler& scheduler_;
    const std::function<Picoseconds()> now_;
    Random* random_;
    std::vector<Channel> channels_;
    const Addr common_;                        // where the registers behind the channels begin
    std::uint32_t settings_[2] = {}, gates_[8] = {};
    std::uint32_t levels_ = 0;
};

}  // namespace vitaemu
