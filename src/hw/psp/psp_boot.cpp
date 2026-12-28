#include "hw/psp/psp_boot.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace vitaemu {
namespace {

// Where the ARM keeps the two, by its own addresses: ours to choose.
constexpr Addr kMain = 0x40000000, kBuffer = 0x50000000;
constexpr std::uint32_t kMainSize = 0x4000000, kBufferSize = 0x100000, kStride = 2048;
constexpr unsigned kWidth = 480, kHeight = 272;
constexpr Picoseconds kLook = 100'000'000;  // 100 us

// In main memory, as the ARM's driver has them.
constexpr std::uint32_t kLoaderAt = 0x600000, kFlashAt = 0x3000000, kHandshakeAt = 0x3D78000, kRandomAt = 0x3FFF00;
constexpr std::uint32_t kModeAt = 0x1FF0004, kPspMode = 7;
// In the SRAM both sides share.
constexpr std::uint32_t kStartWord = 0xFBC, kChallengeAt = 0xFC0, kCalls = 0x800, kAnswers = 0x840;
// The SRAM's access modes.
constexpr std::uint32_t kArmOnly = 4, kPspOnly = 0, kBoth = 10;
constexpr unsigned kPipes = 3;

}  // namespace

PspBoot::PspBoot(const Files& files, KeyStore keys, Bytes console_seed)
    : edram_(std::make_shared<Ram>(pspmap::edram_size)),
      main_(std::make_shared<Ram>(kMainSize)),
      buffer_(std::make_shared<Ram>(kBufferSize)),
      answer_(files.answer) {
    if (files.boot_rom.size() != kChallengeAt + 64 || files.challenge.size() != 64 || files.answer.size() != 64)
        throw std::runtime_error("the PSP's boot ROM is 4 KiB, its challenge and its answer 64 bytes each");
    if (files.boot_loader.size() > kFlashAt - kLoaderAt || files.flash.size() > kHandshakeAt - kFlashAt)
        throw std::runtime_error("the PSP's boot loader or its files are too large for their places");
    kermit_ = std::make_unique<Kermit>(scheduler_, diag_, edram_,
                                       std::vector<PspBus::Memory>{{kMain, main_}, {kBuffer, buffer_}});
    kermit_->set_keys(std::move(keys), std::move(console_seed));
    kermit_->on_arm_interrupt = [this](unsigned n) { line(n); };
    kermit_->on_picture = [this] { take_picture(); };
    picture_ = {kWidth, kHeight, std::vector<std::uint32_t>(kWidth * kHeight, 0xFF000000u)};

    const std::uint32_t at[pspmap::banks] = {0, 0x1000000, 0x1000000, 0x3000000};
    for (unsigned n = 0; n < pspmap::banks; n++)
        kermit_->arm_grab()->write(0x120 + 4 * n, 4, (kMain + at[n]) | 1);
    std::ranges::copy(files.flash, main_->bytes().begin() + kFlashAt);
    std::ranges::copy(files.boot_loader, main_->bytes().begin() + kLoaderAt);
    set_word(pspmap::main + kRandomAt, 0x5EED5EED);
    set_word(pspmap::main + kModeAt, kPspMode);

    Device& sram = *kermit_->arm_sram();
    Device& access = *kermit_->arm_regbus();
    access.write(4, 4, kArmOnly);
    const auto put = [&sram](std::uint32_t to, const Bytes& bytes) {
        for (std::size_t i = 0; i < bytes.size(); i++)
            sram.write(to + static_cast<std::uint32_t>(i), 1, bytes[i]);
    };
    put(0, files.boot_rom);
    put(kChallengeAt, files.challenge);
    sram.write(kStartWord, 4, 0);  // a cold start
    access.write(4, 4, kPspOnly);

    kermit_->set_reset(false);
    const std::pair<Addr, std::uint32_t> writes[] = {
        {0x24, 0xFF0000}, {0x28, 0}, {0xC0, 0},       {0x34, kWidth},    {0x38, 0},
        {0x3C, kHeight},  {0x40, 0}, {0x4C, kBuffer}, {0x78, 0},         {0x84, 0},
        {0x50, kStride},  {0x94, 2}, {0x98, 1},       {0xC0, 0x1000000}, {0x04, 1}};
    for (const auto& [to, value] : writes)
        kermit_->lcd_dma()->write(to, 4, value);
    scheduler_.schedule(kLook, [this] { look(); });
}

std::uint32_t PspBoot::word(std::uint32_t physical) {
    std::uint8_t b[4];
    if (!kermit_->bus().bus().read_block(physical, b))
        throw std::runtime_error("no such word in the PSP's memory");
    return b[0] | b[1] << 8 | b[2] << 16 | std::uint32_t{b[3]} << 24;
}

void PspBoot::set_word(std::uint32_t physical, std::uint32_t value) {
    const std::uint8_t b[4] = {static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                               static_cast<std::uint8_t>(value >> 16), static_cast<std::uint8_t>(value >> 24)};
    if (!kermit_->bus().bus().write_block(physical, b))
        throw std::runtime_error("no such word in the PSP's memory");
}

// 1 from the PSP: its proof is in the SRAM. 2 back, then 3 from it, then 0.
void PspBoot::look() {
    constexpr std::uint32_t kAt = pspmap::main + kHandshakeAt;
    const std::uint32_t now = word(kAt);
    if (step_ == Step::Started && now == 1) {
        Device& sram = *kermit_->arm_sram();
        Device& access = *kermit_->arm_regbus();
        access.write(4, 4, kArmOnly);
        bool right = true;
        for (unsigned i = 0; i < 64; i++)
            right &= sram.read(kChallengeAt + i, 1) == answer_[i];
        access.write(4, 4, kBoth);
        if (!right) {
            diag_.stop("PSP boot", "the boot loader's answer is not the one the secure module knows");
            return;
        }
        for (unsigned n = 0; n < Kermit::kLines; n++) {
            if (n != 1 && n != 14)
                kermit_->arm_lines()->write(0x80 + 4 * n, 4, ~0u);
        }
        set_word(kAt, 2);
        step_ = Step::Answered;
    } else if (step_ == Step::Answered && now == 3) {
        set_word(kAt, 0);
        step_ = Step::Through;
        return;
    }
    scheduler_.schedule(kLook, [this] { look(); });
}

void PspBoot::raise(unsigned n) {
    kermit_->arm_lines()->write(0x80 + 4 * n, 4, ~0u);
    kermit_->arm_lines()->write(4 * n, 4, ~0u);
}

// Lines 4 to 6 are calls; 10 asks to be told when the ARM's display is at its end.
void PspBoot::line(unsigned n) {
    scheduler_.schedule(1'000'000, [this, n] {
        if (n == 10)
            raise(10);
        if (n < 4 || n >= 4 + kPipes)
            return;
        Device& sram = *kermit_->arm_sram();
        const unsigned pipe = n - 4;
        const std::uint32_t what = sram.read(kCalls + 8 * pipe, 4);
        const std::uint32_t request = sram.read(kCalls + 8 * pipe + 4, 4);
        calls_.push_back({pipe, what >> 16, what & 0xFFFF, request, scheduler_.now()});
        raise(n);  // taken
        if (const auto result = on_call ? on_call(calls_.back()) : std::nullopt) {
            const std::uint32_t box = kAnswers + 32 * pipe;
            const std::uint32_t from = request & 0x1FFFFFFF;
            const std::uint32_t words[] = {static_cast<std::uint32_t>(*result),
                                           static_cast<std::uint32_t>(*result >> 32), word(from + 4), 0,
                                           word(from + 8)};
            for (unsigned i = 0; i < 5; i++)
                sram.write(box + 4 * i, 4, words[i]);
            raise(7 + pipe);
        }
    });
}

void PspBoot::take_picture() {
    const std::uint8_t* from = buffer_->bytes().data();
    for (unsigned y = 0; y < kHeight; y++)
        std::memcpy(&picture_.pixels[y * kWidth], from + y * kStride, kWidth * 4);
}

}  // namespace vitaemu
