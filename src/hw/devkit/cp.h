// A development kit's communication processor: what it answers on the kit's debug links, and
// what it passes between them and a PC. Nothing of the computer behind it.
// docs/superpowers/specs/2026-12-23-communication-processor-design.md.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/board/controls.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

// Seconds since 1970, and what the user's time is ahead of them.
struct CpClock {
    std::uint32_t seconds = 1'767'225'600;  // the start of 2026: a fixed date, so that runs repeat
    std::uint32_t difference = 0;
};

class Cp;
// The cable from the CP to a PC. A machine has its CP attached before it runs; `detached`
// comes while both are still there.
class CpNetwork {
public:
    virtual ~CpNetwork() = default;
    virtual void attached(Cp& cp, Scheduler& scheduler) = 0;
    virtual void detached() = 0;
    virtual void controls(const Controls& /*unused*/) {}  // what the user holds
};

class Cp {
public:
    static constexpr Picoseconds kAnswerAfter = 100'000'000;  // 0.1 ms (docs/STANDINS.md)
    static constexpr std::uint32_t kFirmware = 0x01030001;    // 1.3.0.1, which the 3.65 update has
    // `clock`: its own when the machine's is 0. `now` is where the
    // machine is inside its slice, which `scheduler` learns at the end.
    Cp(const CpClock& clock, Scheduler& scheduler, Diagnostics& diag, std::function<Picoseconds()> now,
       std::uint32_t firmware = kFirmware);

    // A whole packet that arrived on a link: the SDIO function and its channel.
    void receive(unsigned link, unsigned channel, ByteSpan packet);
    std::function<void(unsigned link, unsigned channel, Bytes packet)> send;
    const CpClock& clock() const { return clock_; }  // when the machine's was 0, as it is set now
    std::function<void()> on_alarm_set;              // an event was scheduled
    // The kit has the CP switch it off, or off and on again: its updater does. Just after the answer.
    std::function<void(bool restart)> on_power;
    std::uint32_t firmware() const { return firmware_; }  // its version; another one after an update
    bool holds_power() const { return holds_power_; }     // nobody is to switch it off: it is being updated

    // The PC. While there is none, the kit's links are told that they are down.
    void pc(bool there);
    void from_pc(ByteSpan packet);  // whole; what nobody takes comes back behind an error
    std::function<void(ByteSpan packet)> to_pc;
    std::function<std::size_t()> waiting;      // of what `send` got, the packets the kit has not taken
    bool takes(std::uint32_t protocol) const;  // the kit has it, and is awake
    bool kit_ready() const;                    // it said so, or that it is awake again; the kernel's links do not count
    std::size_t on_the_way() const { return scheduled_ + (waiting ? waiting() : 0); }

private:
    struct Link {
        unsigned link = 0, channel = 0;
        std::uint16_t node = 0;
        bool sleeps = false;  // it is told that it is down, and no more until it wakes
        bool ready = false;
    };
    void dcmp(unsigned link, unsigned channel, ByteSpan packet);
    void cpup(unsigned link, unsigned channel, ByteSpan packet);
    void power_order(std::uint32_t order);
    bool update(std::uint32_t code, ByteSpan own,
                const std::function<void(std::initializer_list<std::uint32_t>)>& reply);
    void power_goes(bool restart);
    void answer(unsigned link, unsigned channel, Bytes packet);
    void connection(const Link& to, bool up);
    void power(unsigned link, unsigned channel, ByteSpan packet);
    void protocol_notice(unsigned link, unsigned channel, ByteSpan packet);
    void refuse(ByteSpan packet);

    struct Route {
        unsigned link = 0, channel = 0;
        std::uint32_t owner = 0;  // itself, or the protocol whose second number it is
        Bytes notice;             // the kit's packet that said so
    };
    // A program of its own that the kit brings it. It is counted, and not kept: this CP has nothing to run it on.
    struct Update {
        std::uint32_t version, size, context, arrived = 0;
        bool whole = false;  // the kit said so
    };
    std::optional<Update> update_;
    std::uint32_t updates_ = 0, firmware_;
    bool on_after_update_ = false;
    std::vector<Link> links_;                // that told of their power; the kernel's only once they are ready
    std::map<std::uint32_t, Route> routes_;  // by protocol
    bool pc_ = false, pc_was_there_ = false, holds_power_ = false;
    std::size_t scheduled_ = 0;

    CpClock clock_;
    Scheduler& scheduler_;
    Diagnostics& diag_;
    const std::function<Picoseconds()> now_;
};

}  // namespace vitaemu
