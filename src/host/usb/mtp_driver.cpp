#include "host/usb/mtp_driver.h"

#include <cstdint>
#include <format>
#include <utility>

namespace vitaemu {

namespace {

constexpr std::uint16_t kSony = 0x054C, kConsole = 0x04E4;  // psp2 usbmtp
constexpr std::uint8_t kSetConfiguration = 9;

// The first interface with a bulk IN, a bulk OUT and an interrupt IN endpoint.
std::optional<MtpEndpoints> find_mtp(const Bytes& config) {
    MtpEndpoints found;
    bool usable = false;
    for (std::size_t at = 0; at + 2 <= config.size();) {
        const std::size_t length = config[at];
        const std::uint8_t type = config[at + 1];
        if (length < 2 || length > config.size() - at)
            return std::nullopt;
        if (type == 4 && length >= 9) {    // interface
            usable = config[at + 3] == 0;  // alternate setting 0
            found = {};
            found.interface_number = config[at + 2];
        } else if (type == 5 && length >= 7 && usable) {  // endpoint
            const unsigned address = config[at + 2];
            const unsigned number = address & 0xF;
            const unsigned kind = config[at + 3] & 3;
            const unsigned size = rd16(config, at + 4) & 0x7FF;
            if (number && size && kind == 2 && (address & 0x80)) {
                found.in = number;
                found.in_size = size;
            } else if (number && size && kind == 2) {
                found.out = number;
                found.out_size = size;
            } else if (number && kind == 3 && (address & 0x80)) {
                found.interrupt = number;
            }
            if (found.in && found.out && found.interrupt)
                return found;
        }
        at += length;
    }
    return std::nullopt;
}

std::string name_of(const Bytes& device) { return std::format("{:04X}:{:04X}", rd16(device, 8), rd16(device, 10)); }

}  // namespace

MtpDriver::MtpDriver(std::unique_ptr<MtpProgram> program, UsbLog log)
    : program_(std::move(program)), log_(std::move(log)) {}

MtpDriver::~MtpDriver() = default;

std::optional<std::string> MtpDriver::refuses(const UsbDescriptors& device) const {
    if (rd16(device.device, 8) != kSony || rd16(device.device, 10) != kConsole)
        return name_of(device.device) + " is not a console";
    if (!find_mtp(device.configuration))
        return "no interface with the MTP endpoints";
    return std::nullopt;
}

void MtpDriver::attached(UsbLink& link, const UsbDescriptors& device, Port port) {
    link_ = &link;
    port_ = std::move(port);
    name_ = name_of(device.device);
    if (const std::optional<MtpEndpoints> found = find_mtp(device.configuration))
        endpoints_ = *found;
    refused_ = false;
    control_.start(0x00, kSetConfiguration, device.configuration[5], 0, 0, device.device[7]);
    port_.wake();
}

void MtpDriver::detached() {
    link_ = nullptr;
    if (!pipe_)
        return;
    pipe_->detach();
    pipe_.reset();
}

UsbDriver::Step MtpDriver::step() {
    if (refused_)
        return Step::Idle;
    return pipe_ ? pipe_->step() : configure();
}

UsbDriver::Step MtpDriver::configure() {
    switch (control_.step(*link_)) {
    case UsbControl::Step::Wait: return Step::Idle;
    case UsbControl::Step::Moved: return Step::Moved;
    case UsbControl::Step::Failed:
        refused_ = true;
        log_("usb: the console refuses its configuration");
        return Step::Idle;
    case UsbControl::Step::Done: break;
    }
    log_("usb: a console at high speed, " + name_ + ", configured");
    pipe_ = std::make_unique<MtpPipe>(*link_, *program_, log_, endpoints_, port_.wake);
    program_->attached(*pipe_);
    return Step::Moved;  // the interrupt endpoint is listened to from now on
}

}  // namespace vitaemu
