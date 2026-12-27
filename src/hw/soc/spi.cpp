#include "hw/soc/spi.h"

namespace vitaemu {

void Spi::reset() {
    tx_.clear();
    rx_.clear();
    enable_ = control_ = mode_ = 0;
    request_ = ready_ = false;
}

std::uint32_t Spi::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x00: {  // receive FIFO, one 16-bit word a read
        if (rx_.empty())
            throw UnmappedOffset(name(), offset);
        std::uint32_t word = rx_.front();
        rx_.pop_front();
        if (rx_.empty()) {
            word |= 0xFF00;  // an odd byte count: the line idles high
        } else {
            word |= std::uint32_t{rx_.front()} << 8;
            rx_.pop_front();
        }
        return word;
    }
    case 0x08: return control_;
    case 0x10: return enable_;
    case 0x20: return mode_;
    case 0x24: return 0;  // no overrun or error is ever raised
    case 0x28: return static_cast<std::uint32_t>((rx_.size() + 1) / 2);
    case 0x2C: return static_cast<std::uint32_t>((tx_.size() + 1) / 2);
    default: throw UnmappedOffset(name(), offset);
    }
}

void Spi::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x04:
        tx_.push_back(static_cast<std::uint8_t>(value));
        tx_.push_back(static_cast<std::uint8_t>(value >> 8));
        break;
    case 0x08:  // only the value second_loader writes is modelled
        if (value != 0)
            throw UnmappedOffset(name(), offset);
        control_ = value;
        break;
    case 0x10:
        if (value > 1)
            throw UnmappedOffset(name(), offset);
        enable_ = value;
        break;
    case 0x20:
        if (value != 0)
            throw UnmappedOffset(name(), offset);
        mode_ = value;
        break;
    case 0x24: break;  // write one to clear; nothing is ever set
    default: throw UnmappedOffset(name(), offset);
    }
}

// NOLINTNEXTLINE(bugprone-exception-escape): an exchange of bytes over the wires, not a swap of two values
std::uint8_t Spi::swap(std::uint8_t received) {
    std::uint8_t out = 0xFF;
    if (!tx_.empty()) {
        out = tx_.front();
        tx_.pop_front();
    }
    rx_.push_back(received);
    return out;
}

void Spi::request(bool level) {
    if (level == request_)
        return;
    request_ = level;
    if (!level) {
        if (ready_) {
            ready_ = false;
            if (on_ready)
                on_ready(false);
        }
        return;
    }
    if (enable_ != 1 || !on_transfer)
        return;
    const Bytes sent(tx_.begin(), tx_.end());
    tx_.clear();
    const Bytes received = on_transfer(sent);
    rx_.insert(rx_.end(), received.begin(), received.end());
    transfers_++;
    ready_ = true;
    if (on_ready)
        on_ready(true);
}

}  // namespace vitaemu
