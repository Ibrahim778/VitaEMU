// What the console's power chips measure: the battery, and whether the charger is plugged
// in. The default is a healthy battery, four fifths full, running the console.
#pragma once

#include <cstdint>

namespace vitaemu {

struct Battery {
    unsigned percent = 80;          // state of charge
    unsigned health = 100;          // percent of the capacity it had when new
    unsigned full_mah = 2210;       // what it holds when full
    unsigned millivolts = 3950;
    int milliamps = -250;           // into the battery; negative: it is being drained
    int temperature = 250;          // tenths of a degree Celsius
    unsigned cycles = 30;           // full charges so far
    bool charger = false;           // the charger is plugged in
    bool operator==(const Battery&) const = default;
};

}  // namespace vitaemu
