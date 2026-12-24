#include "hw/syscon/power_chips.h"

#include <algorithm>

#include "core/device.h"

namespace vitaemu {
namespace {

constexpr const char* kController = "syscon power controller";
constexpr const char* kBattery = "syscon charger and battery gauge";

// The power controller. 0xD0 says which revision it is; which one a console has, we do not know.
constexpr std::uint8_t kRevision = 0xD0;
constexpr std::uint16_t kRevisionValue = 0x0001;
// 0x81-0x84 are the levels of its regulators.
constexpr std::uint8_t kKept[] = {0x0F, 0x60, 0x81, 0x82, 0x83, 0x84, 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xAA, 0xAB};

bool kept(std::uint8_t number) { return std::find(std::begin(kKept), std::end(kKept), number) != std::end(kKept); }

// The charger. The first byte of its version is what makes the firmware look after the charge.
constexpr std::uint8_t kVersion = 0xA0, kStatus = 0xA1, kUsbStatus = 0xA2, kFirstKept = 0xA3, kLastKept = 0xA8;
constexpr std::uint8_t kVersionBytes[2] = {0x80, 0x31};
constexpr std::uint8_t kOnAdapter = 0x01, kBatteryIn = 0x02, kCharging = 0x04;  // status, first byte
constexpr std::uint8_t kAdapterCharges = 0x40;                                  // register 0xA3, first byte
constexpr std::uint8_t kBatteryChargeOff = 0x80;                                // register 0xA3, second byte
constexpr std::uint8_t kAdapterChargeOn = 0x20;                                 // status, second byte

// The gauge's standard commands.
constexpr std::uint8_t kControl = 0x00, kTemperature = 0x06, kVoltage = 0x08, kRemaining = 0x10, kFull = 0x12,
                       kCurrent = 0x14, kTimeToEmpty = 0x16, kCycles = 0x2A, kChargeState = 0x2C, kHealth = 0x28,
                       kInternalTemperature = 0x20, kDesign = 0x3C, kDataClass = 0x3E, kDataBlock = 0x3F, kData = 0x40;
// Control orders. It answers three: what it is, and its firmware's and hardware's versions.
constexpr std::uint16_t kDeviceType = 1, kFirmware = 2, kHardware = 3, kHibernate = 0x11, kReset = 0x41;
constexpr std::uint16_t kDeviceTypeValue = 0x0520, kFirmwareValue = 0x0409, kHardwareValue = 0x00A7;
// The maker's block of its data flash, class 57: the one thing read from it is which data it is.
constexpr std::uint8_t kMakerClass = 0x39;
constexpr std::uint16_t kDataVersion = 0x0001;

constexpr int kZeroCelsius = 2731;  // the gauge's temperatures are tenths of a kelvin
constexpr unsigned kHealthMeasured = 1;  // the high byte of the health: it has been worked out

}  // namespace

void PowerController::start(bool read) {
    if (!read)
        number_ = 0;
    reading_ = read;
    count_ = 0;
}

void PowerController::write(std::uint8_t byte) {
    switch (count_++ % 3) {
        case 0:
            number_ = byte;
            if (!kept(byte) && byte != kRevision)
                throw UnmappedOffset(kController, byte);
            return;
        case 1:
            if (!kept(number_))
                throw UnmappedOffset(kController, number_);
            registers_[number_] = static_cast<std::uint16_t>(byte << 8 | (registers_[number_] & 0xFF));
            return;
        default:
            registers_[number_] = static_cast<std::uint16_t>((registers_[number_] & 0xFF00) | byte);
            if (on_change)
                on_change();
    }
}

std::uint8_t PowerController::read() {
    if (count_ > 1 || (!kept(number_) && number_ != kRevision))
        throw UnmappedOffset(kController, number_);
    const std::uint16_t v = number_ == kRevision ? kRevisionValue : registers_[number_];
    return static_cast<std::uint8_t>(count_++ ? v : v >> 8);
}

void PowerController::stop() {
    if (!reading_ && count_ % 3 == 2)  // half a value
        throw UnmappedOffset(kController, number_);
    count_ = 0;
}

std::uint16_t PowerController::value(std::uint8_t number) const { return registers_.at(number); }

void BatteryChip::start(bool read) {
    // A repeated start ends the write before it.
    take_write();
    if (read)
        read_ = 0;
}

void BatteryChip::stop() { take_write(); }

void BatteryChip::write(std::uint8_t byte) {
    if (written_ == bytes_.size())
        throw UnmappedOffset(kBattery, bytes_[0]);
    bytes_[written_++] = byte;
    number_ = bytes_[0];
}

// What a write was for shows only at its end, by its length.
void BatteryChip::take_write() {
    const unsigned n = written_;
    written_ = 0;
    if (n <= 1)  // nothing, or the number of what is read next
        return;
    if (number_ >= kFirstKept && number_ <= kLastKept && n == 3) {
        charger_[number_ - kFirstKept] = {bytes_[1], bytes_[2]};
        return;
    }
    if (number_ == kControl && n == 3) {
        order_ = static_cast<std::uint16_t>(bytes_[1] | bytes_[2] << 8);
        if (order_ == kDeviceType || order_ == kFirmware || order_ == kHardware || order_ == kHibernate || order_ == kReset)
            return;
    }
    if (n == 2 && ((number_ == kDataClass && bytes_[1] == kMakerClass) || (number_ == kDataBlock && bytes_[1] == 0)))
        return;
    throw UnmappedOffset(kBattery, number_);
}

std::uint16_t BatteryChip::word(std::uint8_t number) const {
    const Battery& b = battery_;
    const unsigned remaining = b.full_mah * std::min(b.percent, 100u) / 100;
    switch (number) {
        case kControl:
            if (order_ == kDeviceType)
                return kDeviceTypeValue;
            if (order_ == kFirmware)
                return kFirmwareValue;
            if (order_ == kHardware)
                return kHardwareValue;
            break;
        case kTemperature:
        case kInternalTemperature: return static_cast<std::uint16_t>(kZeroCelsius + b.temperature);
        case kVoltage: return static_cast<std::uint16_t>(b.millivolts);
        case kRemaining: return static_cast<std::uint16_t>(remaining);
        case kFull: return static_cast<std::uint16_t>(b.full_mah);
        case kDesign: return static_cast<std::uint16_t>(b.health ? b.full_mah * 100 / b.health : b.full_mah);
        case kCurrent: return static_cast<std::uint16_t>(b.milliamps);
        case kTimeToEmpty:  // minutes; all ones: it is not being drained
            return static_cast<std::uint16_t>(b.milliamps < 0 ? remaining * 60 / static_cast<unsigned>(-b.milliamps) : 0xFFFF);
        case kCycles: return static_cast<std::uint16_t>(b.cycles);
        case kChargeState: return static_cast<std::uint16_t>(b.percent);
        case kHealth: return static_cast<std::uint16_t>(kHealthMeasured << 8 | std::min(b.health, 100u));
        case kData: return kDataVersion;
    }
    throw UnmappedOffset(kBattery, number);
}

std::uint8_t BatteryChip::read() {
    if (read_ > 1)
        throw UnmappedOffset(kBattery, number_);
    const unsigned n = read_++;
    if (number_ < kVersion)
        return static_cast<std::uint8_t>(word(number_) >> 8 * n);
    if (number_ == kVersion)
        return kVersionBytes[n];
    const std::uint8_t battery_charge = charger_[0][1] & kBatteryChargeOff, adapter_charge = charger_[0][0] & kAdapterCharges;
    if (number_ == kStatus) {
        const bool charging = battery_.charger && !battery_charge && battery_.percent < 100;
        if (n == 0)
            return static_cast<std::uint8_t>(kBatteryIn | (battery_.charger ? kOnAdapter : 0) | (charging ? kCharging : 0));
        return adapter_charge ? kAdapterChargeOn : 0;
    }
    if (number_ == kUsbStatus)  // no USB cable
        return 0;
    if (number_ <= kLastKept)
        return charger_[number_ - kFirstKept][n];
    throw UnmappedOffset(kBattery, number_);
}

}  // namespace vitaemu
