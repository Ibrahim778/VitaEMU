// The motion sensor chip's program in an update, and the chip's flash with it.
#pragma once

#include <cstdint>
#include <optional>

#include "common/bytes.h"
#include "firmware/keys.h"

namespace vitaemu {

struct MotionProgram {
    std::uint16_t version = 0;
    std::uint32_t address = 0;
    Bytes code;
};

// Of the decrypted package's contents. FormatError for a header, a size or a sum that is wrong.
MotionProgram parse_motion_program(ByteSpan decrypted);

// The decrypted package for chips of this type in an update; none if it has none.
std::optional<Bytes> find_motion_package(ByteSpan pup, const KeyStore& keys, unsigned board_type);

inline constexpr unsigned kMotionBoardType = 7;  // the chip of the console VitaEMU emulates
inline constexpr std::size_t kMotionFlashSize = 0x10000;
inline constexpr std::uint32_t kMotionProgramAt = 0x3000;                     // in the flash
inline constexpr std::uint32_t kMotionBlockAt[3] = {0xFC00, 0xF800, 0xF400};  // calibration blocks 0 to 2

// The whole flash: what the loader says of the board, the program, and the calibration,
// which stays as it is in `old` (kMotionFlashSize bytes) if that is given and is erased
// otherwise.
Bytes motion_flash_image(const MotionProgram& program, unsigned board_type, ByteSpan old = {});

}  // namespace vitaemu
