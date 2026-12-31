// A PC on a development kit's cable that has nothing but a controller: what is held on it goes
// to the kit through the communication processor, by the protocol that a kit has for that
// (CTRLP). It works on the machine's clock, so that runs repeat. docs/hardware/debug-sdio.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "hw/devkit/cp.h"

namespace vitaemu {

class PcController : public CpNetwork {
public:
    // `say` is told, once, if the kit does not take what is pressed.
    explicit PcController(std::function<void(const std::string&)> say) : say_(std::move(say)) {}

    void attached(Cp& cp, Scheduler& scheduler) override;
    void detached() override;
    void controls(const Controls& held) override;

private:
    struct Held {
        std::uint32_t buttons = 0;
        std::array<std::uint8_t, 4> sticks{0x80, 0x80, 0x80, 0x80};
        bool operator==(const Held&) const = default;
    };
    void arm();
    void look();
    void press();
    void from_kit(ByteSpan packet);

    std::function<void(const std::string&)> say_;
    Held held_;
    std::optional<Held> told_ = Held{};  // none: the kit may or may not have it
    Picoseconds told_at_ = 0;
    deci4p::Starter starter_{0};
    bool there_ = false;  // the PC is
    bool asked_ = false;  // and the answer has not come
    std::uint32_t number_ = 0;
    bool refused_ = false;
    Cp* cp_ = nullptr;
    Scheduler* scheduler_ = nullptr;
    std::uint64_t timer_ = 0;
};

}  // namespace vitaemu
