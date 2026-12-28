// A USB 1.1 hub with four ports: full speed to the host, full and low speed behind it, so all
// of it is the OHCI companion's. USB 1.1 and 2.0, chapter 11.
#pragma once

#include <array>
#include <cstdint>

#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/usb/usb_node.h"

namespace vitaemu {

class UsbHub : public UsbLink {
public:
    static constexpr unsigned kPorts = 4;
    UsbHub(Diagnostics& diag, Scheduler& scheduler) : diag_(diag), scheduler_(scheduler) {}
    ~UsbHub() override;
    UsbHub(const UsbHub&) = delete;
    UsbHub& operator=(const UsbHub&) = delete;
    UsbHub(UsbHub&&) = delete;
    UsbHub& operator=(UsbHub&&) = delete;
    // A device at port 1 to 4, or nullptr. It outlives the hub or is taken out first; the hub uses its on_change.
    void plug(unsigned number, UsbLink* device);

    bool pulled_up() const override { return true; }  // it has its own power supply
    Speed speed() const override { return Speed::Full; }
    void begin_bus_reset() override;
    void end_bus_reset() override {}
    bool wants_frames() const override;
    void start_of_frame(unsigned number) override;
    UsbNode* behind(unsigned address) override;
    Answer setup(std::span<const std::uint8_t, 8> packet) override;
    Answer in(unsigned endpoint, Bytes& packet) override;
    Answer out(unsigned endpoint, ByteSpan packet) override;

private:
    struct Port {
        UsbNode node;
        std::uint32_t status = 0;  // wPortStatus, and wPortChange above it
        std::uint64_t reset = 0;   // the end of its reset, in the scheduler; 0: none
    };
    Port* port_of(unsigned index);
    void look(Port& port);  // whether its device is there to be seen
    void changed(Port& port, std::uint32_t bits);
    void begin_reset(Port& port);
    void reset_ends(Port& port);
    bool feature(unsigned request, unsigned what, unsigned index);  // false: refused
    Answer refuse(const std::string& why);

    Diagnostics& diag_;
    Scheduler& scheduler_;
    std::array<Port, kPorts> ports_;
    unsigned configuration_ = 0;
    Bytes reply_;  // of the control transfer under way
    enum class Stage { None, Reply, Done } stage_ = Stage::None;
};

}  // namespace vitaemu
