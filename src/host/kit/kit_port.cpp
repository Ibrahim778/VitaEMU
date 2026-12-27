#include "host/kit/kit_port.h"

#include <stdexcept>
#include <utility>

namespace vitaemu {

namespace {
constexpr Picoseconds kLook = 1'000'000'000;   // 1 ms
constexpr std::size_t kEnough = 16;            // packets on their way to the kit
constexpr std::size_t kMostUnread = 64 << 20;  // of what a PC does not read
}  // namespace

KitPort::KitPort(std::uint16_t port, std::function<void(const std::string&)> say) : say_(std::move(say)) {
    if (!listener_.listen_loopback(port)) {
        throw std::runtime_error("port " + std::to_string(port) +
                                 " of 127.0.0.1 cannot be opened: something else has it");
    }
}

void KitPort::attached(Cp& cp, Scheduler& scheduler) {
    cp_ = &cp;
    scheduler_ = &scheduler;
    cp.to_pc = [this](ByteSpan packet) { out_.insert(out_.end(), packet.begin(), packet.end()); };
    cp.pc(pc_.has_value());
    arm();
}

void KitPort::detached() {
    if (scheduler_ && timer_)
        scheduler_->cancel(timer_);
    timer_ = 0;
    if (cp_)
        cp_->to_pc = nullptr;
    cp_ = nullptr;
    scheduler_ = nullptr;
}

void KitPort::arm() {
    timer_ = scheduler_->schedule(kLook, [this] {
        look();
        arm();
    });
}

void KitPort::hang_up(const std::string& why) {
    pc_.reset();
    in_.clear();
    out_.clear();
    say_("kit port: " + why);
    cp_->pc(false);
}

void KitPort::look() {
    if (pc_)
        serve(*pc_);
    while (std::optional<NetStream> caller = listener_.accept()) {
        if (pc_)
            continue;  // one at a time: this one is closed again
        pc_ = std::move(caller);
        say_("kit port: a PC is there; from here on two runs are not alike");
        cp_->pc(true);
    }
}

void KitPort::serve(NetStream& pc) {
    try {
        while (cp_->on_the_way() < kEnough) {
            if (const std::optional<Bytes> packet = deci4p::take_packet(in_)) {
                cp_->from_pc(*packet);
            } else if (!pc.receive(in_, deci4p::kLargest)) {
                break;
            }
        }
    } catch (const FormatError&) {
        hang_up("what the PC sent is not a DECI4P packet: it was sent away");
        return;
    }
    std::size_t sent = 0;
    while (sent < out_.size()) {
        const std::size_t took = pc.send(ByteSpan(out_).subspan(sent));
        if (!took)
            break;
        sent += took;
    }
    out_.erase(out_.begin(), out_.begin() + static_cast<std::ptrdiff_t>(sent));
    if (pc.state() == NetStream::State::Closed && cp_->on_the_way() < kEnough) {
        hang_up("the PC has gone");
        return;
    }
    if (out_.size() > kMostUnread) {
        hang_up("the PC reads nothing: it was sent away");
        return;
    }
}

}  // namespace vitaemu
