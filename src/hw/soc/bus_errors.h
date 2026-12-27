// The chip's bus error registers: what somebody on the buses asked for and nothing answered.
// docs/hardware/interconnect.md, "Bus errors".
#pragma once

#include <cstdint>
#include <functional>
#include <map>

#include "common/bytes.h"
#include "core/device.h"

namespace vitaemu {

// They lie in the pages of a dozen devices. So this is no device of its own: whoever has the bus asks here for what the
// bus did not answer.
class BusErrors {
public:
    static constexpr unsigned kInterrupt = 32;  // 33 for the secure side's
    // Somebody who asks: the number the buses know it by, and the agent through which it is on the first of them.
    struct Master {
        std::uint8_t id;
        Addr agent;
    };
    static constexpr Master arm(unsigned core) { return {static_cast<std::uint8_t>(1 + core), 0xEC040000}; }
    static Master dmac(unsigned n);  // 0-6

    std::function<void(bool secure, bool level)> on_interrupt;

    // Nothing answered there. The first of a kind is kept.
    void note(const Master& master, Addr addr, bool write, bool secure);
    // Of these registers; false if it is none of them, or a write of one that is not known to take any. What is
    // written to an agent's status or to its log goes from it, and with the last of its status its bus's flag.
    bool read(Addr addr, unsigned size, std::uint32_t& value) const;
    bool write(Addr addr, unsigned size, std::uint32_t value);
    std::uint64_t noted() const { return noted_; }

private:
    static bool known(Addr addr);
    void line(bool secure);

    std::map<Addr, std::uint32_t> words_;  // those that are not 0
    bool level_[2] = {};
    std::uint64_t noted_ = 0;
};

}  // namespace vitaemu
