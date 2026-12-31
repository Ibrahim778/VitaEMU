// The driver for a console's MTP: it sets the configuration, opens the pipes and hands them to a program.
#pragma once

#include <memory>
#include <optional>
#include <string>

#include "host/usb/mtp_pipe.h"
#include "host/usb/usb_control.h"
#include "host/usb/usb_driver.h"

namespace vitaemu {

class MtpDriver : public UsbDriver {
public:
    MtpDriver(std::unique_ptr<MtpProgram> program, UsbLog log);
    ~MtpDriver() override;
    MtpDriver(const MtpDriver&) = delete;
    MtpDriver& operator=(const MtpDriver&) = delete;
    MtpDriver(MtpDriver&&) = delete;
    MtpDriver& operator=(MtpDriver&&) = delete;

    std::optional<std::string> refuses(const UsbDescriptors& device) const override;
    void attached(UsbLink& link, const UsbDescriptors& device, Port port) override;
    void detached() override;
    Step step() override;
    std::size_t moved() const override { return pipe_ ? pipe_->moved() : control_.moved(); }

private:
    Step configure();

    std::unique_ptr<MtpProgram> program_;
    UsbLog log_;
    UsbLink* link_ = nullptr;
    Port port_;
    std::string name_;  // vendor and product
    MtpEndpoints endpoints_;
    UsbControl control_;
    bool refused_ = false;
    std::unique_ptr<MtpPipe> pipe_;  // once it is configured
};

}  // namespace vitaemu
