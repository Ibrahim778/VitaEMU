#include "hw/motion/stm32_block.h"

#include <cstdio>

namespace vitaemu {

void Stm32Event::arm(Picoseconds delay) {
    cancel();
    armed_ = true;
    delay_ = delay;
    wires_.later([this, generation = generation_] {
        if (generation != generation_)
            return;
        id_ = wires_.scheduler.schedule(delay_, [this] {
            id_ = 0;
            armed_ = false;
            fire_();
        });
    });
}

void Stm32Event::cancel() {
    ++generation_;
    armed_ = false;
    if (id_)
        wires_.scheduler.cancel(id_);
    id_ = 0;
}

bool Stm32Block::open(Addr offset, unsigned size) {
    if (offset % 4 != 0 || !(size == 4 || (halfwords_ && size == 2)))
        missing(offset);
    if (!clocked || clocked())
        return true;
    if (!quiet_)
        stop("its clock is off, at offset " + std::to_string(offset));
    return false;
}

std::uint32_t Stm32Block::read(Addr offset, unsigned size) {
    return open(offset, size) ? load(offset) : 0;
}

void Stm32Block::write(Addr offset, unsigned size, std::uint32_t value) {
    if (open(offset, size))
        store(offset, value);
}

void Stm32Block::stop(const std::string& what) {
    wires_.diag.stop("motion chip", std::string(name_) + ": " + what);
}

bool Stm32Block::only(Addr offset, std::uint32_t value, std::uint32_t allowed) {
    if (!(value & ~allowed))
        return true;
    char text[96];
    std::snprintf(text, sizeof text, "bits 0x%08X at offset 0x%02X are not modelled", value & ~allowed, offset);
    stop(text);
    return false;
}

}  // namespace vitaemu
