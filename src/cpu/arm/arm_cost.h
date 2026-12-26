// How long an instruction of a Cortex-A9 takes.
#pragma once

#include <cstdint>

#include "cpu/arm/arm_core.h"

namespace vitaemu {

// In parts of a clock (ArmCore::kParts); an ArmCost. It is what the next few instructions take with this
// one, less what they take without it, as far as the core would work on them together; and a share for
// what the caches miss, which is not looked at. docs/hardware/cortex-a9.md, "How long things take".
unsigned arm_cost(const ArmInstruction& at);

// The same without that share.
unsigned arm_work(const ArmInstruction& at);

}  // namespace vitaemu
