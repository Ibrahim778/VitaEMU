// Where a camera's pictures come in: the CSI-2 receiver, and the interface behind it that puts
// one picture after another into three buffers in memory. docs/hardware/camera.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/board/camera_sensor.h"
#include "hw/register_list.h"

namespace vitaemu {

std::shared_ptr<RegisterList> make_csi_receiver();  // 0xE3050000, 0xE3060000; size 0x1000

class CameraPort : public Device {  // 0xE3020000, 0xE3030000; size 0x1000
public:
    CameraPort(unsigned port, std::shared_ptr<const RegisterList> receiver, Bus& bus, Diagnostics& diag,
               Scheduler& scheduler);
    ~CameraPort() override;
    CameraPort(const CameraPort&) = delete;
    CameraPort& operator=(const CameraPort&) = delete;
    CameraPort(CameraPort&&) = delete;
    CameraPort& operator=(CameraPort&&) = delete;

    // The camera: how long a picture takes, nothing while it sends none; and what it sees,
    // nothing if it cannot send that.
    std::function<std::optional<Picoseconds>()> period;
    std::function<std::optional<CameraPicture>(std::uint64_t number, unsigned width, unsigned height)> see;

    std::function<void(bool)> on_interrupt;
    std::function<void()> on_alarm_set;

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t at(Addr offset) const { return regs_[offset / 4]; }
    void wait();
    void picture();
    void line();
    void halt();

    const std::string name_;
    const std::shared_ptr<const RegisterList> receiver_;
    Bus& bus_;
    Diagnostics& diag_;
    Scheduler& scheduler_;
    std::array<std::uint32_t, 0x31> regs_{};
    std::uint64_t event_ = 0;   // not 0: started
    std::uint64_t number_ = 0;  // of the next picture
    unsigned buffer_ = 0;       // the one it goes to
    std::uint32_t filled_ = 0, status_ = 0;
    bool level_ = false;
};

}  // namespace vitaemu
