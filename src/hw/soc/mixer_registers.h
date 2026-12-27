// The registers of an audio mixer's processor by their numbers, and its flags: for the interpreter
// and the translator. 0 and 1 are always 0 and 1. docs/hardware/audio.md.
#pragma once

#include <cstdint>

namespace vitaemu::mixer {

constexpr unsigned kX = 0x02, kY = 0x03;  // what the multiplier and the ALU work with
constexpr unsigned kP = 0x08, kPLow = 0x09, kPWord = 0x0A, kPTop = 0x0B, kA = 0x0C, kALow = 0x0D, kAWord = 0x0E,
                   kATop = 0x0F;
constexpr unsigned kPointer[4] = {0x12, 0x13, 0x1A, 0x1B},
                   kRing[4] = {0x16, 0x17, 0x1E, 0x1F};  // two for x memory, two for y memory
constexpr unsigned kStep[4] = {0x14, 0x14, 0x1C, 0x1C}, kSecondStep[4] = {0x15, 0x15, 0x1D, 0x1D};
constexpr unsigned kMemoryOperand = 0x20, kInput = 0x40, kOutput = 0x42, kEnables = 0x58, kJump = 0x5B, kTimes = 0x5C,
                   kLoop = 0x5D, kLoopEnd = 0x5E;
constexpr unsigned kMode = 0x60, kClearedOnce = 0x62, kCommand = 0x64, kPort = 0x65, kFlags = 0x66;

// Flags, by the numbers that conditions have for them.
constexpr unsigned kIsZero = 1, kIsNegative = 2, kIsLimited = 3, kHasCommand = 6, kIsRead = 7;
constexpr std::int32_t flag(unsigned number) { return 1 << number; }
constexpr std::int32_t kOutside = flag(kHasCommand) | flag(kIsRead);  // the ARM's side sets these

}  // namespace vitaemu::mixer
