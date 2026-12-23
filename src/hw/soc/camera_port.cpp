#include "hw/soc/camera_port.h"

#include <cstdio>
#include <utility>

#include "common/bytes.h"

namespace vitaemu {

namespace {
constexpr Addr kStop = 0x00, kStart = 0x04, kState = 0x08, kInput = 0x0C, kOrder = 0x14, kOutput = 0x24, kLast = 0x28, kWindow = 0x30,
               kWidth = 0x34, kLeft = 0x38, kHeight = 0x3C, kTop = 0x40, kPitch = 0x50, kChromaPitch = 0x5C, kFirst = 0x90, kFilled = 0xB4,
               kStatus = 0xBC, kEnabled = 0xC0;
constexpr Addr kBuffer[3][3] = {{0x4C, 0x54, 0x58}, {0x78, 0x7C, 0x80}, {0x84, 0x88, 0x8C}};  // Y, Cb, Cr
constexpr std::uint32_t kPicture = 0x0100'0000;                                                 // of the status: one is complete
constexpr std::uint32_t kYuv422 = 0x0030'1101, kPlanes = 0x00FF'0000;                          // what comes in, and how it is put down
constexpr Picoseconds kPatience = 1'000'000'000'000 / 30;                                       // how often a silent camera is looked at

bool keeps(Addr o) {
    return o == kInput || o == kOrder || o == 0x18 || o == kOutput || o == kLast || (o >= kWindow && o <= kTop) || (o >= 0x4C && o <= kChromaPitch) ||
           (o >= 0x78 && o <= kFirst) || o == kEnabled;
}
}  // namespace

std::shared_ptr<RegisterList> make_csi_receiver() {
    using Kind = RegisterList::Kind;
    return std::make_shared<RegisterList>("csi", std::map<Addr, Kind>{{0x000, Kind::ReadWrite}, {0x008, Kind::ReadWrite}, {0x014, Kind::ReadZero},
                                                                    {0x028, Kind::ReadWrite}, {0x08C, Kind::ReadWrite}, {0x100, Kind::ReadWrite}});
}

CameraPort::CameraPort(unsigned port, std::shared_ptr<const RegisterList> receiver, Bus& bus, Diagnostics& diag, Scheduler& scheduler)
    : name_("cif " + std::to_string(port)), receiver_(std::move(receiver)), bus_(bus), diag_(diag), scheduler_(scheduler) {}

CameraPort::~CameraPort() { halt(); }

void CameraPort::halt() {
    if (event_)
        scheduler_.cancel(std::exchange(event_, 0));
}

void CameraPort::reset() {
    halt();
    regs_.fill(0);
    filled_ = status_ = 0;
    line();
}

void CameraPort::line() {
    const bool level = status_ && at(kEnabled);
    if (level != level_ && on_interrupt)
        on_interrupt(level);
    level_ = level;
}

void CameraPort::wait() {
    const std::optional<Picoseconds> time = period ? period() : std::nullopt;
    const bool comes = time && receiver_->peek(0x000) && receiver_->peek(0x008);
    event_ = scheduler_.schedule(comes ? *time : kPatience, [this, comes] {
        if (comes)
            picture();
        if (!diag_.stopped())
            wait();
    });
    if (on_alarm_set)
        on_alarm_set();
}

void CameraPort::picture() {
    const auto stop = [&](const char* why) {
        char text[200];
        std::snprintf(text, sizeof text, "%s: %s: input 0x%08x, output 0x%08x, order 0x%x, %u by %u from %u, %u, window 0x%x, buffers 0x%x", name(), why,
                      static_cast<unsigned>(at(kInput)), static_cast<unsigned>(at(kOutput)), static_cast<unsigned>(at(kOrder)), static_cast<unsigned>(at(kWidth)),
                      static_cast<unsigned>(at(kHeight)), static_cast<unsigned>(at(kLeft)), static_cast<unsigned>(at(kTop)), static_cast<unsigned>(at(kWindow)), static_cast<unsigned>(at(kLast)));
        diag_.stop("unknown camera mode", text);
    };
    const unsigned width = at(kWidth), height = at(kHeight);
    if (at(kInput) != kYuv422 || at(kOutput) != kPlanes || at(kOrder) || at(kWindow) || at(kLeft) || at(kTop) || at(kLast) != 2 || width % 2 ||
        !width || !height || width > 4096 || height > 4096)
        return stop("only YCbCr 4:2:2 in three planes and three buffers is modelled");
    const Picture seen = see(number_++, width, height);
    Bytes luma(width), chroma[2] = {Bytes(width / 2), Bytes(width / 2)};
    for (unsigned y = 0; y < height; y++) {
        int sum[2] = {};
        for (unsigned x = 0; x < width; x++) {
            // BT.601, with black at 16 and white at 235
            const std::uint32_t p = seen.pixels[std::size_t{y} * width + x];
            const int r = p & 0xFF, g = p >> 8 & 0xFF, b = p >> 16 & 0xFF;
            luma[x] = static_cast<std::uint8_t>((66 * r + 129 * g + 25 * b + 128) / 256 + 16);
            sum[0] += -38 * r - 74 * g + 112 * b;
            sum[1] += 112 * r - 94 * g - 18 * b;
            if (x % 2)
                for (int c = 0; c < 2; c++)
                    chroma[c][x / 2] = static_cast<std::uint8_t>((std::exchange(sum[c], 0) + 256 * 256 + 256) / 512);
        }
        bool there = bus_.write_block(at(kBuffer[buffer_][0]) + y * at(kPitch), luma);
        for (int c = 0; c < 2; c++)
            there = there && bus_.write_block(at(kBuffer[buffer_][1 + c]) + y * at(kChromaPitch), chroma[c]);
        if (!there)
            return stop("a buffer is not all memory");
    }
    filled_ = buffer_ + 1;
    buffer_ = (buffer_ + 1) % 3;
    status_ |= kPicture;
    line();
}

std::uint32_t CameraPort::read(Addr offset, unsigned size) {
    if (size == 4 && keeps(offset))
        return at(offset);
    switch (size == 4 ? offset : ~Addr{0}) {
    case kState: return event_ != 0;
    case kFilled: return filled_;
    case kStatus: return status_;
    default: throw UnmappedOffset(name(), offset);
    }
}

void CameraPort::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && keeps(offset)) {
        regs_[offset / 4] = value;
        return line();
    }
    if (size != 4 || (offset != kStop && offset != kStart && offset != kStatus))
        throw UnmappedOffset(name(), offset);
    if (offset == kStatus) {
        status_ &= ~value;
        return line();
    }
    if (value != 1)
        return diag_.stop("unknown camera mode", name_ + ": started or stopped with something else than 1");
    halt();
    if (offset == kStart) {
        buffer_ = at(kFirst) % 3;
        wait();
    }
}

}  // namespace vitaemu
