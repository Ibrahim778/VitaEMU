#include "hw/devkit/pc_controller.h"

#include <cstdio>

namespace vitaemu {

namespace {
constexpr std::uint32_t kProtocol = 0x2C000;
constexpr std::uint16_t kNodePc = 0x4000, kEmulate = 0x10, kEmulated = 0x11;
constexpr std::size_t kFront = deci4p::kHeader + 8;  // length and code, and a number that the answer has too
constexpr std::uint32_t kData = 16;                  // of the buttons and the sticks, with this length
constexpr std::uint8_t kDcmpError = 3;
constexpr std::size_t kDcmpFront = deci4p::kHeader + 4;  // behind it stands what was refused
constexpr Picoseconds kLook = 16'000'000'000, kPatience = 1'000'000'000'000;
constexpr Picoseconds kAgain = 30'000'000'000'000;  // the kit holds what it was told for 3600 of its samples, a minute
constexpr std::uint32_t kNotTheConsoles = ~button::power;
}  // namespace

void PcController::attached(Cp& cp, Scheduler& scheduler) {
    cp_ = &cp;
    scheduler_ = &scheduler;
    told_ = Held{};
    starter_ = deci4p::Starter(kProtocol);
    there_ = asked_ = false;
    cp.to_pc = [this](ByteSpan packet) { from_kit(packet); };
    arm();
}

void PcController::detached() {
    if (scheduler_ && timer_)
        scheduler_->cancel(timer_);
    timer_ = 0;
    if (cp_)
        cp_->to_pc = nullptr;
    cp_ = nullptr;
    scheduler_ = nullptr;
}

void PcController::controls(const Controls& held) { held_ = {held.buttons & kNotTheConsoles, held.sticks}; }

void PcController::arm() {
    timer_ = scheduler_->schedule(kLook, [this] {
        look();
        arm();
    });
}

// The PC comes once the kit has the protocol: a kit in its first setup says for long that it is not
// ready, but a PC may come before. After a sleep it says only that it is awake. It has room for one
// request, and refuses another until its answer has gone.
void PcController::look() {
    if (!there_ && (cp_->takes(kProtocol) || cp_->kit_ready())) {
        there_ = true;
        cp_->pc(true);
    }
    if (!cp_->takes(kProtocol))
        return;
    const Picoseconds passed = scheduler_->now() - told_at_;
    if (asked_ && passed >= kPatience) {
        told_.reset();
        asked_ = false;
    }
    if (starter_.started() && !asked_ && (told_ != held_ || (held_ != Held{} && passed >= kAgain)))
        press();
}

// To port 0, all controllers together: the kit takes nothing for another.
void PcController::press() {
    told_ = held_;
    told_at_ = scheduler_->now();
    asked_ = true;
    Bytes p = deci4p::packet(kFront + 4 + kData, kNodePc, deci4p::kNodeKit, kProtocol);
    wr16(p, deci4p::kHeader, static_cast<std::uint16_t>(p.size() - deci4p::kHeader));
    wr16(p, deci4p::kHeader + 2, kEmulate);
    wr32(p, deci4p::kHeader + 4, ++number_);
    wr32(p, kFront + 4, kData);
    wr32(p, kFront + 8, held_.buttons);
    for (std::size_t i = 0; i < 8;
         i++)  // the sticks twice: as programs usually have them, and with the whole of their way
        p[kFront + 12 + i] = held_.sticks[i % 4];
    cp_->from_pc(p);
}

void PcController::from_kit(ByteSpan p) {
    if (const std::optional<Bytes> order = starter_.packet(p))
        cp_->from_pc(*order);
    if (!asked_)
        return;
    if (deci4p::protocol(p) == deci4p::kDcmp && p.size() >= kDcmpFront + deci4p::kHeader &&
        p[deci4p::kHeader] == kDcmpError && deci4p::protocol(p.subspan(kDcmpFront)) == kProtocol) {
        told_.reset();
        asked_ = false;
        return;  // the next look sends it again
    }
    if (deci4p::protocol(p) != kProtocol || p.size() < kFront + 4 || rd16(p, deci4p::kHeader + 2) != kEmulated ||
        rd32(p, deci4p::kHeader + 4) != number_)
        return;
    asked_ = false;
    const std::uint32_t error = rd32(p, kFront);
    if (error && !std::exchange(refused_, true)) {
        char text[96];
        std::snprintf(text, sizeof text, "controller: the kit does not take what is pressed: error 0x%x",
                      static_cast<unsigned>(error));
        say_(text);
    }
}

}  // namespace vitaemu
