#include "hw/board/camera_sensor.h"

#include <algorithm>
#include <array>
#include <utility>

// No multiply and add in one: not every compiler rounds that the same.
#ifdef _MSC_VER
#pragma fp_contract(off)
#else
#pragma STDC FP_CONTRACT OFF
#endif

namespace vitaemu {

namespace {
constexpr std::uint16_t kIdentity = 0x300A, kRevision = 0x302A, kSends = 0x0100, kReset = 0x0103;
constexpr std::uint16_t kDivider = 0x3035, kMultiplier = 0x3036, kFirstDivider = 0x3037, kLine = 0x380C,
                        kLines = 0x380E, kLimit = 0x4302;  // of the clock; clocks, lines; of Y
constexpr std::uint16_t kExposure = 0x3500, kByHand = 0x3503,
                        kGain = 0x350A;  // 20 bits, in 16ths of a line; what is not automatic; in 16ths
constexpr std::uint16_t kLeft = 0x3800, kTop = 0x3802, kRight = 0x3804,
                        kBottom = 0x3806;  // of the sensor's pixels, the last ones too
constexpr std::uint16_t kWidth = 0x3808, kHeight = 0x380A, kAcross = 0x3810,
                        kDown = 0x3812;  // what it sends; what is left out at each edge
constexpr std::uint16_t kEveryAcross = 0x3814, kEveryDown = 0x3815, kFlip = 0x3820, kMirror = 0x3821;
constexpr std::uint16_t kBrightest = 0x3A0F, kDarkest = 0x3A10,
                        kMostGain = 0x3A18;  // of the automatic exposure: where it is content; its limit
constexpr std::uint8_t kReversed = 6;  // of the flip and the mirror: in the sensor, and in what works on its picture

// The light is ours, and the lens shows 60 degrees across 640 pixels, which is what the
// console's panorama takes it to do (docs/STANDINS.md). The middle of the pixels is where it looks.
constexpr double kFocal = 554.2562584220407, kMiddleAcross = 328, kMiddleDown = 244;
constexpr std::uint64_t kLight = 150 * 16 * 16;  // exposure times gain at which a colour comes out as it is drawn

// Four times the light is twice the value, as after a gamma of 2.
unsigned root(std::uint64_t v) {
    std::uint64_t low = 0;
    std::uint64_t high = 1u << 31;
    while (high - low > 1)
        (((low + high) / 2) * ((low + high) / 2) <= v ? low : high) = (low + high) / 2;
    return static_cast<unsigned>(low);
}

Vec3 along(const Vec3& a, double by) { return {a.x * by, a.y * by, a.z * by}; }
Vec3 plus(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
int luma(const std::array<int, 3>& c) { return 299 * c[0] + 587 * c[1] + 114 * c[2]; }  // BT.601 in thousandths

// How many of the sensor's pixels one that is sent stands for, by an increment register.
// 0: an increment that is not modelled.
int pixels_each(unsigned increment) {
    switch (increment) {
    case 0x11: return 1;
    case 0x31: return 2;
    default: return 0;
    }
}

// Two pixels beside each other, red, green and blue to 255.
void put(CameraPicture& seen, bool narrow, const std::array<int, 3> (&two)[2]) {
    int cb = 0;
    int cr = 0;
    for (const auto& c : two) {
        const int y = luma(c);
        seen.planes[0].push_back(static_cast<std::uint8_t>(narrow ? 16 + y * 219 / 255000 : y / 1000));
        cb += (c[2] * 1000 - y) / 177;
        cr += (c[0] * 1000 - y) / 140;
    }
    const auto chroma = [&](int sum) {  // of two, in tenths
        return static_cast<std::uint8_t>(std::clamp((narrow ? sum * 224 / 255 : sum) / 20 + 128, 0, 255));
    };
    seen.planes[1].push_back(chroma(cb));
    seen.planes[2].push_back(chroma(cr));
}
}  // namespace

CameraSensor::CameraSensor(bool front) : front_(front), registers_(0x10000) { clear(); }

void CameraSensor::clear() {
    std::ranges::fill(registers_, std::uint8_t{0});
    registers_[kIdentity] = 0x77;
    registers_[kIdentity + 1] = 0x35;
    registers_[kRevision] = 0xE0;
}

void CameraSensor::start(bool read) {
    if (!read)
        addressed_ = 0;
}

void CameraSensor::write(std::uint8_t byte) {
    if (addressed_ < 2) {
        at_ = static_cast<std::uint16_t>(addressed_++ == 0 ? byte << 8 : (at_ & 0xFF00) | byte);
        return;
    }
    if (at_ != kIdentity && at_ != kIdentity + 1 && at_ != kRevision)
        registers_[at_] = byte;
    if (at_ == kReset && (byte & 1))
        clear();
    at_++;
}

std::uint8_t CameraSensor::read() { return registers_[at_++]; }

bool CameraSensor::sends() const { return (registers_[kSends] & 1) && period(); }

// The pixels' clock goes with the multiplier and the two dividers. How fast it is altogether is
// from the driver, which has 65.7 microseconds for a line at 30 pictures a second: 12 MHz with
// 0x44 over 2 and 2 (docs/STANDINS.md).
Picoseconds CameraSensor::period() const {
    const Picoseconds multiplier = registers_[kMultiplier];
    const Picoseconds dividers = Picoseconds{registers_[kDivider]} / 16 * (registers_[kFirstDivider] & 0xF);
    return multiplier ? Picoseconds{word(kLine)} * word(kLines) * dividers * 17'000'000 / (12 * multiplier) : 0;
}

void CameraSensor::look_at(std::shared_ptr<const Scene> scene, std::function<ConsoleAxes()> console) {
    scene_ = std::move(scene);
    console_ = std::move(console);
}

// The largest Y it is let send, in ten bits, tells the range: 235 of 255, or all.
bool CameraSensor::narrow() const { return word(kLimit) == 235 * 4; }

// Eight bars of colour, grey steps below them, and a white mark that goes across in two
// seconds. The front camera's bars run the other way.
CameraPicture CameraSensor::test_card(std::uint64_t number, unsigned width, unsigned height) const {
    static constexpr std::array<std::uint8_t, 8> kBars = {7, 3, 6, 2, 5, 1, 4, 0};  // red 1, green 2, blue 4
    const bool limited = narrow();
    const auto mark = static_cast<unsigned>(number % 60 * width / 60);
    CameraPicture seen{width, height, {}};
    for (auto& plane : seen.planes)
        plane.reserve(std::size_t{width} * height);
    for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < width; x += 2) {
            std::array<int, 3> two[2];
            for (unsigned at = x; at < x + 2; at++) {
                const unsigned bar = at * 8 / width;
                const unsigned colour = kBars[front_ ? 7 - bar : bar];
                std::array<int, 3>& c = two[at - x];
                c = {colour & 1 ? 255 : 0, colour & 2 ? 255 : 0, colour & 4 ? 255 : 0};
                if (y * 4 >= height * 3) {
                    c[0] = c[1] = c[2] = static_cast<int>(bar * 255 / 7);
                } else if (y * 8 >= height * 5) {
                    c[0] = c[1] = c[2] = at >= mark && at < mark + width / 32 ? 255 : 32;
                }
            }
            put(seen, limited, two);
        }
    }
    return seen;
}

// The window less the edges, made into the size that is sent. With an increment of 3 and 1
// every second pixel is left out, and the edges count what is left.
std::optional<CameraSensor::Window> CameraSensor::window(unsigned width, unsigned height) const {
    const int every = pixels_each(registers_[kEveryAcross]);
    const int columns = static_cast<int>(word(kRight)) + 1 - static_cast<int>(word(kLeft)) -
                        2 * every * static_cast<int>(word(kAcross));
    const int rows =
        static_cast<int>(word(kBottom)) + 1 - static_cast<int>(word(kTop)) - 2 * every * static_cast<int>(word(kDown));
    const unsigned flip = registers_[kFlip] & kReversed;
    const unsigned mirror = registers_[kMirror] & kReversed;
    if (!every || registers_[kEveryDown] != registers_[kEveryAcross] || columns <= 0 || rows <= 0 ||
        word(kWidth) != width || word(kHeight) != height || (flip && flip != kReversed) ||
        (mirror && mirror != kReversed))
        return std::nullopt;
    Window w{static_cast<double>(word(kLeft) + every * word(kAcross)),
             static_cast<double>(word(kTop) + every * word(kDown)), static_cast<double>(columns) / width,
             static_cast<double>(rows) / height};
    if (mirror) {
        w.left += columns;
        w.across = -w.across;
    }
    if (flip) {
        w.top += rows;
        w.down = -w.down;
    }
    return w;
}

// What it does by itself: it chooses the exposure, and the gain when a whole picture's time is
// not enough, so that the mean of the picture is what it is told; and says so in the registers.
void CameraSensor::expose(int mean) {
    const bool own_exposure = !(registers_[kByHand] & 1);
    const bool own_gain = !(registers_[kByHand] & 2);
    const std::uint64_t aim = registers_[kBrightest] + registers_[kDarkest];
    const std::uint64_t twice = 2 * static_cast<std::uint64_t>(std::max(mean, 1));
    const auto wanted = static_cast<unsigned>(aim * aim * kLight / (twice * twice));
    const unsigned longest = std::max(word(kLines) * 16u, 16u);
    unsigned gain = own_gain ? 16 : std::max(word(kGain) & 0x3FF, 1u);
    unsigned exposure = own_exposure ? std::clamp(wanted / gain, 1u, longest)
                                     : (registers_[kExposure] & 0xF) << 16 | word(kExposure + 1);
    if (own_gain)
        gain = std::clamp(wanted / std::max(exposure, 1u), 16u, std::max(word(kMostGain) & 0x3FF, 16u));
    if (own_exposure) {
        registers_[kExposure] = static_cast<std::uint8_t>(exposure >> 16);
        registers_[kExposure + 1] = static_cast<std::uint8_t>(exposure >> 8);
        registers_[kExposure + 2] = static_cast<std::uint8_t>(exposure);
    }
    if (own_gain) {
        registers_[kGain] = static_cast<std::uint8_t>(gain >> 8);
        registers_[kGain + 1] = static_cast<std::uint8_t>(gain);
    }
}

std::optional<CameraPicture> CameraSensor::see(std::uint64_t number, unsigned width, unsigned height) {
    if (!scene_)
        return test_card(number, width, height);
    const std::optional<Window> w = window(width, height);
    if (!w)
        return std::nullopt;
    // Both sensors are upside down in the console: their rows go up. The columns go to the
    // right for who looks at the screen in the front one, and to the left in the one behind.
    const ConsoleAxes held = console_();
    const Vec3 ahead = along(held.out, front_ ? kFocal : -kFocal);
    const Vec3 aside = along(held.right, front_ ? 1 : -1);
    const auto ray = [&](unsigned x, unsigned y) {
        const double across = w->left + (x + 0.5) * w->across - kMiddleAcross;
        const double up = w->top + (y + 0.5) * w->down - kMiddleDown;
        return scene_->at(plus(plus(ahead, along(aside, across)), along(held.top, up)));
    };
    std::int64_t sum = 0;
    for (unsigned y = 0; y < 30; y++) {
        for (unsigned x = 0; x < 40; x++)
            sum += luma(ray((2 * x + 1) * width / 80, (2 * y + 1) * height / 60));
    }
    expose(static_cast<int>(sum / (1200 * 256000)));
    const std::uint64_t light =
        std::uint64_t{(registers_[kExposure] & 0xFu) << 16 | word(kExposure + 1)} * (word(kGain) & 0x3FF);
    const std::int64_t by = root(light * 65536 / kLight);  // in 256ths

    CameraPicture seen{width, height, {}};
    for (auto& plane : seen.planes)
        plane.reserve(std::size_t{width} * height);
    const bool limited = narrow();
    for (unsigned y = 0; y < height; y++) {
        for (unsigned x = 0; x < width; x += 2) {
            std::array<int, 3> two[2];
            for (unsigned n = 0; n < 2; n++) {
                two[n] = ray(x + n, y);
                for (int& c : two[n])
                    c = static_cast<int>(std::min<std::int64_t>(c * by >> 16, 255));
            }
            put(seen, limited, two);
        }
    }
    return seen;
}

}  // namespace vitaemu
