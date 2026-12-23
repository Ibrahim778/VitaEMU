# Milestone 4 stage 4: the kit's memory, and 0xA9 on both consoles. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents and no advisor
> calls; the final whole-branch review is done in the session too. Subagents only for
> work that can really run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** the unmodified 3.65 loaders show progress code `0xA9` from all four cores on
both test consoles, which completes milestone 4.

**Architecture:** no new device. Main memory becomes the 1 GiB of a development kit, and
the memory part says so, so that second_loader measures what is there. Emulated RAM is
taken from the host without touching it, so a machine costs only the pages it uses.

**Tech Stack:** C++20, MSVC, the existing `Bus`/`Ram`/`Ddrc`/`VitaMachine`.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-4-arm-design.md` (stage 4 row).
Research: `Research/m4-stage4-research.md`, `Research/wiki/pervasive.wiki` ("revision0"),
`Research/wiki/physical-memory.wiki`.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents,
  logs, tests, commit messages or chat. Text the firmware prints counts as firmware.
- No guest patching beyond STANDINS 6. No silent tolerance: an unmapped access, unknown
  register or unknown device function stops the run.
- Every hardware assumption gets a row in `docs/STANDINS.md`; the next free number is 77.
- psp2 is read for facts, never copied.
- Branch `m4-stage4` from `master`; commit at the end of each task; never push.
- The suite passes with and without the firmware variables.

## What the probe showed (2026-12-22)

A throwaway build with the memory and the part's density switchable, run on both test
consoles. It is not kept; the facts are.

- **The memory is all that was missing.** With RAM at `0x60000000`-`0x7FFFFFFF` the
  default console shows `0xA7`, `0xA8` and `0xA9` from every core, and then both consoles
  stop at the same place: core 0 writes pervasive `+0x110` at pc `51021502`. Nothing
  between `0xA7` and `0xA9` is new.
- **The part can tell the truth.** Mode register 8 = `0x14` (density code 5) on four
  channels is 4 x 256 MiB = 1 GiB. second_loader accepts it and touches no register the
  model lacks. Totals: 64,314,001 instructions on the default console, 63,614,164 with
  `--dip 32`.
- **Same run in every mode.** `--arm-slice 1`, `4096` and `--arm-fresh` list the same
  progress codes in the same places as the default.
- **Two monitor calls from the non-secure world**, on both consoles, by core 0: one
  between `0xA1` and `0xA2`, one between `0xA8` and `0xA9`. Cores 1 to 3 make none.
- **Interrupt controller at the end:** each core's interface has secure control 9 and
  non-secure control 1, so `0xB` in the secure view; the distributor has both worlds on
  (3). No interrupt has been raised.
- **Host memory.** In a Debug build `calloc` writes all of 1 GiB (138 ms, 1 GiB of working
  set), as `std::vector` does; `VirtualAlloc` takes no time and no working set.

**Decision: both.** The memory exists because the part does. 1 GiB is the size of the
modelled hardware (a kit: product code `0x0101`, revision word with bit 31 clear), not of
the switches, so `--dip 32` has it too.

**Left as it is.** The second bank stays at 16 MiB: nothing reads or writes it beyond one
word before `0xA9`. Its STANDINS row gets what is now known about the real size.

**Not in this stage.** Pervasive `+0x110` and the eMMC from the ARM's side: the SD host
controllers are milestone 6 in the parent design (5 is the syscon), with its own design.

## Review Focus

1. A PC that cannot give 1 GiB: a message that says so and exit status 1, not a crash.
2. An access just past the end of memory, `0x80000000` for the Cmep: a stop, on a machine
   with the full gigabyte.
3. The upper half is memory of its own: a write at `0x60000000` does not show at
   `0x40000000`.
4. The Cmep's DMA (Bigmac) reaches the upper half as it does the lower.
5. A console and image made by an earlier build run without being made again.

## Tasks

### Task 1: RAM that costs what it uses

**Files:** create `src/core/ram.cpp`; modify `src/core/bus.h` (`Ram`), `CMakeLists.txt`
(source of `vitaemu_core`, test name), `tests/tests_arm.cpp:342`; test in
`tests/tests_m3.cpp`.

**Interfaces, produced:**

```cpp
// Zero-filled memory. The host gives a page when it is first touched. std::runtime_error
// if the host cannot promise that much; std::logic_error for a size of 0.
class Ram {
public:
    explicit Ram(std::size_t size);
    ~Ram();
    Ram(const Ram&) = delete;
    Ram& operator=(const Ram&) = delete;
    std::span<std::uint8_t> bytes() { return {data_, size_}; }
    ByteSpan bytes() const { return {data_, size_}; }
private:
    std::uint8_t* data_;
    std::size_t size_;
};
```

- [ ] **Step 1: the failing test**, `ram_costs_what_it_uses` in `tests/tests_m3.cpp`:

```cpp
void ram_costs_what_it_uses() {
    Ram small(3);
    CHECK(small.bytes().size() == 3 && small.bytes()[0] == 0 && small.bytes()[2] == 0);
    CHECK(throws<std::logic_error>([] { Ram none(0); }));
    // More than any host has: an error that says what was wanted, not a crash.
    try {
        Ram huge(std::size_t{1} << 46);
        CHECK(false);
    } catch (const std::runtime_error& e) {
        CHECK(std::string(e.what()).find("67108864 MiB") != std::string::npos);
    }
#ifdef _WIN32
    const std::size_t before = working_set();  // K32GetProcessMemoryInfo, WorkingSetSize
    Ram big(0x40000000);
    CHECK(working_set() - before < 0x1000000);
    big.bytes()[0x3FFFFFFF] = 7;
    CHECK(big.bytes()[0x3FFFFFFF] == 7 && big.bytes()[0x20000000] == 0);
    CHECK(working_set() - before < 0x1000000);
#endif
}
```

- [ ] **Step 2:** run it. Expected: fails (with `std::vector`, `std::bad_alloc` or
  `std::length_error` in place of `std::runtime_error`; then the working set).
- [ ] **Step 3:** implement. Windows: `VirtualAlloc` with `MEM_RESERVE | MEM_COMMIT`,
  `PAGE_READWRITE`, and `VirtualFree`. Elsewhere `std::calloc` and `std::free`. The
  message: `cannot get <n> MiB of memory for the emulated console`, `<n>` rounded up.
  `<windows.h>` stays in `ram.cpp`, with `WIN32_LEAN_AND_MEAN`.
- [ ] **Step 4:** run `ram_costs_what_it_uses bus_ram_alias bus_blocks arm_shares_ram
  vita_machine_memory_map`. Expected: pass. Then the suite without firmware: all pass.
- [ ] **Step 5:** commit, "Emulated memory costs the host only what is touched".

### Task 2: One gigabyte, and a part that says so

**Files:** modify `src/machine/cmep_machine.h` (`dram_bytes`), `src/hw/soc/ddrc.h` (the
default `type_density`, its comment), `tests/tests_hw.cpp` (`ddrc_mode_registers`),
`tests/tests_machine.cpp`, `tests/tests_skbl.cpp`, `CMakeLists.txt`, `docs/STANDINS.md`
(41, 71, new 77), `docs/hardware/ddrc.md`, `docs/hardware/cmep-io.md`,
`docs/boot/kbl-param.md`.

**Interfaces, produced:** `MachineOptions::dram_bytes` = `0x40000000`; `Ddrc`'s default
`type_density` = `0x14`. The second controller keeps `0x10`: nothing reads its part.

- [ ] **Step 1: the failing tests.**
  - `ddrc_mode_registers`: mode register 8 reads `0x1408`, density code 5, and
    `4u * (0x800000u << 5) == MachineOptions{}.dram_bytes`: part and memory agree.
  - New `vita_machine_whole_dram`, a machine with default options:

```cpp
    VitaMachine m(MachineOptions{});
    std::uint32_t v = 1;
    CHECK(m.cmep.bus.write(0x7FFFFFFC, 4, 0x7FFF1234) && m.arm_bus.read(0x7FFFFFFC, 4, v) && v == 0x7FFF1234);
    CHECK(m.arm_bus.write(0x60000000, 4, 0x60001234) && m.cmep.bus.read(0x60000000, 4, v) && v == 0x60001234);
    CHECK(m.arm_bus.read(0x40000000, 4, v) && v == 0);        // not the lower half again
    CHECK(!m.cmep.bus.read(0x80000000, 4, v));                // the Cmep's memory ends here
    CHECK(m.arm_bus.read(0x80000000, 4, v) && v == 0);        // the ARM's second bank begins
    CHECK(!m.arm_bus.read(armmap::dram2 + 0x1000000, 4, v));  // and ends
```

    and in the same test core 0 stores to `0x77F00000` and loads it back, and a Bigmac
    memory copy (as in `bigmac_memset_copy`) goes from `0x40001000` to `0x60001000`.
  - `skbl_reaches_83`: after `reaches_83()`, the word at `0x1F000164` (KBL Param `+0x64`)
    is `0x40000000`, and so is the first word of keyring slot `0x513`.
  - `Skbl::to_the_end()`: both consoles stop at `core 0: write of 4 bytes at e3100110`,
    and `0xA8` and `0xA9` are in the lists for both; `released_console` goes.
- [ ] **Step 2:** run them. Expected: `ddrc_mode_registers` and `vita_machine_whole_dram`
  fail; `skbl_reaches_83` fails with `0x20000000`; `skbl_reaches_a7` fails at the
  read of `77f00000`; `skbl_silent_a9` passes.
- [ ] **Step 3:** change the two defaults. Expected: all of Step 1 pass, and
  `skbl_repeatable`, `skbl_slice_1`, `_16`, `_4096`, `skbl_fresh` with them.
- [ ] **Step 4:** a Release run on the consoles made before this stage (Review Focus 5).
  Expected: exit 0, the stop at `e3100110`, 64,314,001 and 63,614,164 instructions.
- [ ] **Step 5:** documents. STANDINS 41: density code 5, 1 GiB, and that the revision
  word `0x42` is a kit's (bit 31 clear). STANDINS 71: the sources put the real bank at
  512 MiB (SKBL's settings for two channels, psp2, the wiki). STANDINS 77: the
  gigabyte does not depend on the DIP switches; removed when a console can be made as a
  retail one (bit 31 set, 512 MiB). `kbl-param.md`: the size is what second_loader
  measures; switch 210 picks the kernel's layout and does not look at it.
- [ ] **Step 6:** commit, "The kit's gigabyte of memory: 0xA9 on both consoles".

### Task 3: 0xA9 is what this build reaches; milestone 4 complete

**Files:** modify `src/machine/run_command.h:37`, `tests/tests_machine.cpp` (3250 and the
made-up programs that show `0xA7`), `tests/tests_skbl.cpp`, `CMakeLists.txt`, `README.md`,
`docs/boot/kernel-boot-loader.md`, both design documents.

**Interfaces, consumed:** `Skbl::to_the_end()` as Task 2 leaves it; `ArmCore::on_trace`,
whose lines include `exception: smc at <pc>` (each begins `core <n>: `).

- [ ] **Step 1: the failing tests.** `kLastKnownProgress == 0xA9` and the made-up programs
  that show it; `skbl_reaches_a7` becomes `skbl_reaches_a9`; `run_command_real_to_a7`
  becomes `run_command_real_to_a9` (`--until 0xA9`, the codes to `0xa8` in order before
  it, the closing line `reached 0xa9, ...`). In `to_the_end()`, for both consoles:
  - the monitor calls counted since `0xA1`: two by core 0, the first before its `0xA2`
    and the second between its `0xA8` and `0xA9`; none by the others;
  - the interrupt interface reads `0xB` for core 0 and the distributor `3`;
  - no line of the interrupt trace: no interrupt was raised, taken or sent.
- [ ] **Step 2:** run. Expected: the `kLastKnownProgress` checks fail (`0xA7`); the
  monitor call and interrupt controller checks pass at once, being true since Task 2.
  To see that they can fail, expect three calls once and watch it.
- [ ] **Step 3:** `kLastKnownProgress = 0xA9`. Expected: all pass.
- [ ] **Step 4:** documents. `kernel-boot-loader.md`: one account of `0x89` to `0xA9` for
  both consoles, the monitor calls, new counts from the runs, "The rest of the way"
  cut to what is left. README: status, `0xA9`, exit status. The milestone design: its
  stage 4 row done, `+0x110` (the ARM's SD host
  controllers, milestone 6) named as where the run ends. The parent design:
  milestone 4 complete.
- [ ] **Step 5:** both suites. Expected: all pass. Commit, "Milestone 4 complete: 0xA9".

### Task 4: The firmware suite in about half the time

The suite takes as long as `skbl_fresh`, about 200 s, and Task 2 lengthens it. Two causes,
both measured on 2026-12-22: `skbl_repeatable`, the three `skbl_slice_*` and `skbl_fresh`
each boot the default console to the end only to have something to compare with; and
Unicorn, mbedtls and miniz are built without optimisation in Debug (`skbl_slice_1` takes
147 s so, 118 s with them optimised). Our own code stays unoptimised: its checks found
stage 3's array bug.

**Files:** modify `tests/tests_skbl.cpp`, `CMakeLists.txt`.

- [ ] **Step 1:** in `CMakeLists.txt`, for MSVC and only around
  `FetchContent_MakeAvailable`: in `CMAKE_C_FLAGS_DEBUG`, `/Od` becomes `/O2`, `/Ob0`
  becomes `/Ob2`, `/RTC1` goes; restored afterwards. Expected: a clean build with no
  warning D9025, and `/Od` still in `vitaemu_core.vcxproj`.
- [ ] **Step 2:** `finish_digest(Skbl&, const char* test)`: runs `to_the_end()` and, when
  `VITAEMU_DIGEST_DIR` is set, writes the digest to `<dir>/<test>.txt`. The test deletes
  its old file before it boots. `skbl_reaches_a9`, `skbl_repeatable`, `skbl_slice_1`,
  `_16`, `_4096` and `skbl_fresh` each do one boot and end with it; `skbl_repeatable`
  keeps its check at a slice of one instruction. Run by hand without the variable, each
  still checks the codes and the stop.
- [ ] **Step 3: the comparing test,** `skbl_same_run`: skipped without the firmware
  variables or without `VITAEMU_DIGEST_DIR`; otherwise reads the six files and fails,
  naming the file, if one is missing, empty or differs from `skbl_reaches_a9`'s. In ctest
  the six are `FIXTURES_SETUP skbl_digests`, it is `FIXTURES_REQUIRED skbl_digests`, and
  all seven have `ENVIRONMENT VITAEMU_DIGEST_DIR=${CMAKE_BINARY_DIR}/digests` (made by
  CMake). `skbl_same_run` goes into the test list.
- [ ] **Step 4: see it fail.** With the six files there, change one count in
  `skbl_slice_16.txt`, run `vitaemu_tests skbl_same_run` with the variable set: FAIL,
  naming that file. Delete it: FAIL, missing. Then `ctest -R skbl_same_run`: the six run
  first, and all seven pass.
- [ ] **Step 5:** both suites. Expected: without firmware `skbl_*` are skipped, none
  failed; with it all pass, in about 110 s (an estimate). The measured times go into the
  ledger.
- [ ] **Step 6:** commit, "The digest tests boot once each; third-party code optimised in
  Debug".

## After the last task

Self-review of the whole branch against the Review Focus, both suites, a Release build
from the final source, then the merge question to the user.
