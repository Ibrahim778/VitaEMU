#include "host/usb/usb_control.h"

#include <algorithm>
#include <utility>

namespace vitaemu {

UsbControl::Setup UsbControl::setup(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t index,
                                    std::uint16_t length) {
    const auto low = [](std::uint16_t v) { return static_cast<std::uint8_t>(v); };
    const auto high = [](std::uint16_t v) { return static_cast<std::uint8_t>(v >> 8); };
    return {type, request, low(value), high(value), low(index), high(index), low(length), high(length)};
}

void UsbControl::start(const Setup& setup, Bytes out, unsigned packet_size) {
    setup_ = setup;
    stage_ = Stage::Setup;
    length_ = rd16(setup, 6);
    packet_size_ = packet_size;
    out_ = std::move(out);
    sent_ = 0;
    data_.clear();
}

UsbControl::Step UsbControl::step(UsbLink& device) {
    UsbLink::Answer answer = UsbLink::Answer::Ack;
    packet_.clear();
    switch (stage_) {
    case Stage::Setup: answer = device.setup(setup_); break;
    case Stage::DataIn:
    case Stage::StatusIn: answer = device.in(0, packet_); break;
    case Stage::DataOut: {
        const ByteSpan left = ByteSpan(out_).subspan(sent_);
        moved_ = std::min<std::size_t>(left.size(), packet_size_);
        answer = device.out(0, left.first(moved_));
        break;
    }
    case Stage::StatusOut: answer = device.out(0, {}); break;
    }
    if (answer == UsbLink::Answer::Nak)
        return Step::Wait;
    if (answer == UsbLink::Answer::Stall)
        return Step::Failed;
    switch (stage_) {
    case Stage::Setup:
        moved_ = setup_.size();
        if (!length_) {
            stage_ = Stage::StatusIn;
        } else {
            stage_ = setup_[0] & 0x80 ? Stage::DataIn : Stage::DataOut;
        }
        break;
    case Stage::DataIn:
        moved_ = packet_.size();
        if (packet_.size() > packet_size_ || data_.size() + packet_.size() > length_)
            return Step::Failed;  // more than was asked for
        data_.insert(data_.end(), packet_.begin(), packet_.end());
        if (packet_.size() < packet_size_ || data_.size() == length_)
            stage_ = Stage::StatusOut;
        break;
    case Stage::DataOut:
        sent_ += moved_;
        if (sent_ == out_.size())
            stage_ = Stage::StatusIn;
        break;
    case Stage::StatusIn: moved_ = packet_.size(); return packet_.empty() ? Step::Done : Step::Failed;
    case Stage::StatusOut: moved_ = 0; return Step::Done;
    }
    return Step::Moved;
}

}  // namespace vitaemu
