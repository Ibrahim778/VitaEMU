// Whoever looks into the machine while it runs, and holds it: `vitaemu run --gdb` (host/debug).
#pragma once

#include <functional>

namespace vitaemu {

class VitaMachine;

class Debugger {
public:
    Debugger() = default;
    virtual ~Debugger() = default;
    Debugger(const Debugger&) = delete;
    Debugger& operator=(const Debugger&) = delete;
    Debugger(Debugger&&) = delete;
    Debugger& operator=(Debugger&&) = delete;

    // The machine is about to run; `detached` comes before it goes, and another may follow.
    virtual void attached(VitaMachine& machine) = 0;
    virtual void detached() = 0;
    // Asked while the machine is held: true if the user wants the run to end, so that it goes on.
    std::function<bool()> quit;
};

}  // namespace vitaemu
