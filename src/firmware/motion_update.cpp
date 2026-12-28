#include "firmware/motion_update.h"

#include <algorithm>
#include <string>

#include "firmware/pup.h"
#include "firmware/sce.h"

namespace vitaemu {

namespace {

constexpr std::size_t kHeader = 16;
constexpr std::uint32_t kFlashAt = 0x08000000;  // in the chip's address space
constexpr std::size_t kCalibrationAt = kMotionBlockAt[2];
constexpr std::size_t kLoaderInfoAt = 0x200;

[[noreturn]] void bad(const std::string& what) { throw FormatError("motion chip update: " + what); }

}  // namespace

// The header is as it is, the program after it has every bit inverted.
MotionProgram parse_motion_program(ByteSpan decrypted) {
    if (decrypted.size() <= kHeader || rd8(decrypted, 0) != kHeader || rd8(decrypted, 15) != 0)
        bad("not the header of a program");
    const std::uint32_t size = rd32(decrypted, 5);
    const std::uint32_t address = rd32(decrypted, 9);
    if (size != decrypted.size() - kHeader || size > kCalibrationAt - kMotionProgramAt)
        bad("a program of " + std::to_string(size) + " bytes in a package of " + std::to_string(decrypted.size()));
    if (address != kFlashAt + kMotionProgramAt)
        bad("the program is for another address");
    MotionProgram program{rd16(decrypted, 3), address, Bytes(decrypted.begin() + kHeader, decrypted.end())};
    std::uint16_t sum = 0;
    for (std::uint8_t& byte : program.code) {
        byte = static_cast<std::uint8_t>(~byte);
        sum = static_cast<std::uint16_t>(sum + byte);
    }
    if (sum != rd16(decrypted, 13))
        bad("the checksum does not match");
    return program;
}

std::optional<Bytes> find_motion_package(ByteSpan pup, const KeyStore& keys, unsigned board_type) {
    for (const PupEntry& entry : parse_pup(pup).entries) {
        if (!entry.name.starts_with("motionC-"))
            continue;
        const ByteSpan package = sub(pup, entry.offset, entry.size);
        if (spkg_info(package).target != board_type)
            continue;
        for (SceSegment& segment : sce_decrypt(package, keys)) {
            if (segment.index == 2)  // the payload
                return std::move(segment.data);
        }
        bad("the package has no payload");
    }
    return std::nullopt;
}

Bytes motion_flash_image(const MotionProgram& program, unsigned board_type, ByteSpan old) {
    if (program.code.size() > kCalibrationAt - kMotionProgramAt)
        bad("the program does not fit the flash");
    if (!old.empty() && old.size() != kMotionFlashSize)
        bad("the old flash is not 64 KiB");
    Bytes flash(kMotionFlashSize, 0xFF);
    // What the loader tells the program: its version, the board and the board's type.
    wr16(flash, kLoaderInfoAt, 1);
    flash[kLoaderInfoAt + 2] = 0;
    flash[kLoaderInfoAt + 3] = static_cast<std::uint8_t>(board_type);
    std::ranges::copy(program.code, flash.begin() + kMotionProgramAt);
    if (!old.empty())
        std::copy(old.begin() + kCalibrationAt, old.end(), flash.begin() + kCalibrationAt);
    return flash;
}

}  // namespace vitaemu
