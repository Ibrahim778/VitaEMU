#include "hw/motion/ak8975.h"

#include <utility>

#include "hw/motion/motion_sensors.h"

namespace vitaemu {

namespace {
constexpr std::uint8_t kAddress = 0x0C;
constexpr std::uint8_t kWho = 0x00, kInfo = 0x01, kStatus1 = 0x02, kData = 0x03, kStatus2 = 0x09, kControl = 0x0A,
                       kSelfTest = 0x0C, kFuses = 0x10;
constexpr std::uint8_t kPowerDown = 0x0, kSingle = 0x1, kTesting = 0x8, kFuseRom = 0xF;
constexpr std::uint8_t kSelfField = 0x40;
constexpr Picoseconds kMeasurement = 7'300'000'000;  // 7.3 ms (docs/STANDINS.md)

// A field's count in the part's 13 bits.
int counts(double microtesla) {
    const double value = microtesla / SensorScale{}.ut_per_count;
    if (value >= 4095)
        return 4095;
    if (value <= -4096)
        return -4096;
    return static_cast<int>(value < 0 ? value - 0.5 : value + 0.5);
}
}  // namespace

Ak8975::Ak8975(Scheduler& scheduler, std::function<Vec3()> raw_field, std::function<void(bool)> ready)
    : scheduler_(scheduler), raw_field_(std::move(raw_field)), ready_(std::move(ready)) {}

Ak8975::~Ak8975() {
    if (event_)
        scheduler_.cancel(event_);
}

void Ak8975::set_power(bool on) {
    if (powered_ == on)
        return;
    powered_ = on;
    selected_ = false;
    at_ = self_ = 0;
    data_ = {};
    set_mode(kPowerDown);
}

void Ak8975::set_ready(bool ready) {
    if (waiting_ == ready)
        return;
    waiting_ = ready;
    ready_(ready);
}

void Ak8975::set_mode(std::uint8_t mode) {
    if (event_)
        scheduler_.cancel(event_);
    event_ = 0;
    mode_ = mode;
    if (mode == kSingle || mode == kTesting) {
        set_ready(false);
        event_ = scheduler_.schedule(kMeasurement, [this] { measured(); });
    } else if (!powered_) {
        set_ready(false);
    }
}

void Ak8975::measured() {
    event_ = 0;
    std::array<int, 3> value{0, 0, -650};  // what the self test's own field gives
    if (mode_ != kTesting || !(self_ & kSelfField)) {
        const Vec3 field = raw_field_();
        value = {counts(field.x), counts(field.y), counts(field.z)};
    }
    for (unsigned axis = 0; axis < 3; axis++) {
        data_[2 * axis] = static_cast<std::uint8_t>(value[axis]);
        data_[2 * axis + 1] = static_cast<std::uint8_t>(value[axis] >> 8);
    }
    mode_ = kPowerDown;
    set_ready(true);
}

bool Ak8975::start(std::uint8_t address_and_direction) {
    selected_ = powered_ && address_and_direction >> 1 == kAddress;
    reading_ = address_and_direction & 1;
    pointed_ = false;
    return selected_;
}

void Ak8975::unknown(bool write) {
    if (on_unknown)
        on_unknown(at_, write);
}

bool Ak8975::write(std::uint8_t byte) {
    if (!selected_ || reading_)
        return false;
    if (!pointed_) {
        at_ = byte;
        pointed_ = true;
        return true;
    }
    const std::uint8_t mode = byte & 0x0F;
    if (at_ == kControl && (mode == kPowerDown || mode == kSingle || mode == kTesting || mode == kFuseRom)) {
        set_mode(mode);
    } else if (at_ == kSelfTest && !(byte & ~kSelfField)) {
        self_ = byte;
    } else {
        unknown(true);
        return false;
    }
    at_++;
    return true;
}

std::uint8_t Ak8975::read() {
    if (!selected_ || !reading_)
        return 0xFF;
    std::uint8_t value = 0;
    if (at_ == kWho) {
        value = 0x48;
    } else if (at_ == kInfo) {
        value = 0;  // the data sheet names no value
    } else if (at_ == kStatus1) {
        value = waiting_;
    } else if (at_ >= kData && at_ <= kStatus2) {
        value = at_ < kStatus2 ? data_[at_ - kData] : 0;
        set_ready(false);
    } else if (at_ == kControl) {
        value = mode_;
    } else if (at_ == kSelfTest) {
        value = self_;
    } else if (at_ >= kFuses && at_ < kFuses + 3) {
        value = mode_ == kFuseRom ? 128 : 0;  // no adjustment
    } else {
        unknown(false);
        return 0xFF;
    }
    at_++;
    return value;
}

void Ak8975::stop() { selected_ = false; }

}  // namespace vitaemu
