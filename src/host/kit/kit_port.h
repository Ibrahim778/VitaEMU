// The network plug of a development kit's communication processor, on this PC only: a TCP
// port of 127.0.0.1 that speaks what the real one speaks, plain DECI4P packets.
// tools/vitaemu-kit is the program for its other end. docs/hardware/debug-sdio.md.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "host/net/net_socket.h"
#include "hw/devkit/cp.h"

namespace vitaemu {

// Everything here happens on the machine's thread, once in each millisecond of its clock.
class KitPort : public CpNetwork {
public:
    // 0: the system chooses. std::runtime_error if the port cannot be had. `say` is told
    // who comes and goes.
    KitPort(std::uint16_t port, std::function<void(const std::string&)> say);
    std::uint16_t port() const { return listener_.port(); }

    // The PC stays connected while one machine follows another.
    void attached(Cp& cp, Scheduler& scheduler) override;
    void detached() override;

private:
    void arm();
    void look();
    void serve(NetStream& pc);
    void hang_up(const std::string& why);

    std::function<void(const std::string&)> say_;
    NetListener listener_;
    std::optional<NetStream> pc_;
    Bytes in_, out_;
    Cp* cp_ = nullptr;
    Scheduler* scheduler_ = nullptr;
    std::uint64_t timer_ = 0;
};

}  // namespace vitaemu
