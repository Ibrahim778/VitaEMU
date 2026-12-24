// The network at the other end of a network adapter's cable, as the adapter sees it.
#pragma once

#include <functional>

#include "common/bytes.h"
#include "core/scheduler.h"

namespace vitaemu {

// It outlives a machine: after a restart or a sleep the same network has a new adapter.
class NetLink {
public:
    // For what a processor sets off in the middle of its turn, when the scheduler's clock is
    // behind: that processor's time, and who is told that something is due soon.
    struct Turn {
        std::function<Picoseconds()> now;
        std::function<void()> on_alarm_set;
    };
    virtual ~NetLink() = default;
    // The cable goes in, with nothing left of an earlier connection, and out. `detached` comes
    // while the scheduler is still there.
    virtual void attached(Scheduler& scheduler, Turn turn) = 0;
    virtual void detached() = 0;
    // A whole Ethernet frame from the console, without its check sequence.
    virtual void send(ByteSpan frame) = 0;
    // One for the console. It comes from an event of the scheduler, never from inside `send`.
    std::function<void(ByteSpan frame)> on_frame;
};

}  // namespace vitaemu
