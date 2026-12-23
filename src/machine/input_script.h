// What the user does, written down: a run with it goes the same way every time.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/scheduler.h"
#include "hw/board/controls.h"

namespace vitaemu {

struct InputStep {
    Picoseconds at = 0;  // on the machine's clock
    Controls controls;   // from then on
};

// One action a line, after its time in milliseconds; `#` begins a comment.
//   4000 press cross        until `release cross`
//   4200 release cross
//   5000 push circle        for a tenth of a second
//   6000 stick left 0 128   left or right, x and y; 128 128 is let go
//   7000 touch 480 272      in points of the picture, 960 x 544
//   7100 lift
//   8000 tap 480 272        for a tenth of a second
//   9000 cable in           the USB cable; `cable out`
// The steps come in the order of their times. std::invalid_argument, with the line's
// number, for a line that is none of these.
std::vector<InputStep> parse_input_script(const std::string& text);

}  // namespace vitaemu
