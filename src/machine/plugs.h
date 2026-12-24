// The connector at the console's bottom, which takes one plug: the USB cable to a PC or the
// network's adapter. What the user's keys and an input script may do with it.
#pragma once

#include <string>
#include <vector>

#include "hw/board/controls.h"
#include "machine/input_script.h"

namespace vitaemu {

class Plugs {
public:
    // Which of them there is: a PC at the end of the cable (--usb), a network (--network); and in
    // a socket of its own a monitor (--hdmi).
    Plugs(bool pc, bool network, bool monitor = false) : pc_(pc), network_(network), monitor_(monitor) {}

    // The adapter is in as the console is switched on, unless there is a PC too.
    bool network_at_first() const { return network_ && !pc_; }
    bool hdmi_at_first() const { return monitor_; }
    // std::invalid_argument for a script that puts in what there is not, or both at once.
    void check(const std::vector<InputStep>& steps) const;
    // In `keys` each of the two changes over when its key is pressed; `now` is what is in, and is
    // changed. The answer is why a plug does not go in, or empty.
    std::string press(const Controls& keys, Controls& now);

private:
    bool pc_, network_, monitor_;
    bool cable_key_ = false, adapter_key_ = false;  // as last seen
};

}  // namespace vitaemu
