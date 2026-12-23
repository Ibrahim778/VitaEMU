# The eMMC from the ARM, and the kernel's 13 core modules. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents and no advisor
> calls; the final whole-branch review is done in the session too. Subagents only for
> work that can really run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** after 0xA9 the unmodified 3.65 loaders read the eMMC from the ARM, have its
modules decrypted by the real secure_kernel, and start the kernel's 13 core modules, on
both test consoles.

**Architecture:** the existing SD controller and card get a second bus and three answers;
the mailbox gets its second pair of words with their interrupts; blocks the kernel only
sets up get models that take the settings seen and stop at any other. No catch-all.

**Tech Stack:** C++20, MSVC, the existing `Bus`/`Device`/`RegisterList`/`VitaMachine`.

**Spec:** `docs/superpowers/specs/2026-12-22-emmc-from-the-arm-design.md`. Evidence:
`Research/m5-emmc-from-the-arm.md`. The throwaway change in `Research/m5-emmc-probe.patch`
is for facts; its code is not reused.

Helper scripts used below, in the session's scratchpad `$S`: `bt.sh <test>...` builds Debug and
runs the named tests side by side; `full.sh` builds and runs the whole suite with firmware.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents,
  logs, tests, commit messages or chat. Text the firmware prints counts as firmware;
  module names may be used.
- No guest patching beyond STANDINS 6. No silent tolerance: an unmapped access, unknown
  register or unknown device function stops the run.
- Every hardware assumption gets a row in `docs/STANDINS.md`; the next free number is 78.
- psp2 is read for facts, never copied.
- Branch `emmc-arm`; commit at the end of each task; never push.
- The suite passes with and without the firmware variables. Slow tests are separate CTest
  entries and run side by side (`ctest -j 8`).
- Before each run of the real firmware, write down where it is expected to stop.

## Review Focus

1. **A machine with no eMMC.** Every command from the ARM ends in a command time-out, as
   from an empty socket; nothing crashes. (Task 2)
2. **DMA to memory only the ARM has** (`0x80000000`, the compatibility RAM): the run stops
   and says so, and no byte is written. (Task 2)
3. **A message set while the other side clears the last one:** only the bits written as
   ones go, and the line stays high while anything is left. (Task 3)
4. **A Cmep reset with a message pending in word 1:** the Cmep's word and its interrupt go,
   the ARM's word stays, as for word 0. (Task 3)
5. **Someone starts a timer that cannot run:** the stop names the timer, the offset and
   the value, so that the next piece of work knows what is asked for. (Task 5)

## Files

| File | Change |
|---|---|
| `src/hw/emmc/card.{h,cpp}` | silence in the idle state, byte 175 |
| `src/hw/soc/sdif.{h,cpp}` | a name for each controller |
| `src/hw/soc/pervasive.cpp` | six storage words |
| `src/hw/cmep/cmep_io.{h,cpp}` | the mailbox's other words |
| `src/hw/soc/idle_timer.{h,cpp}` | new: a timer that can only be cleared |
| `src/machine/{cmep_machine,vita_machine}.{h,cpp}` | mapping and interrupt lines |
| `tests/tests_storage_hw.cpp`, `tests_hw.cpp`, `tests_machine.cpp` | unit tests and guest programs |
| `tests/tests_skbl.cpp`, `CMakeLists.txt` | the real firmware to its new end |

---

## Stage 1: storage

### Task 1: the card, the controller's name, six pervasive words

**Files:** Modify `src/hw/emmc/card.{h,cpp}`, `src/hw/soc/sdif.{h,cpp}`,
`src/hw/soc/pervasive.cpp`, `docs/hardware/sdif-emmc.md`, `docs/hardware/pervasive.md`.
Test: `tests/tests_storage_hw.cpp`, `tests/tests_hw.cpp`, `CMakeLists.txt` (test list).

**Interfaces:**
- Produces: `Sdif(Bus& bus, Diagnostics& diag, const char* name = "sdif0")`, the name being
  what `name()` returns and what its stops say. `EmmcCard::command` returns false without a
  stop for CMD5, CMD8 and CMD55 in state `Idle`.

- [ ] **Step 1: Write the failing tests**

`emmc_card_not_an_sd_card` (new):

```cpp
CardRig rig;
const auto silent = [&](unsigned index, std::uint32_t arg) {
    EmmcCard::Reply r;
    CHECK(!rig.card.command(index, arg, r) && !rig.diag.stopped());
    CHECK(r.kind == EmmcCard::Kind::None && r.data.empty());
};
rig.ok(0, 0);
silent(8, 0xAA);
silent(5, 0);
silent(55, 0);
rig.select();                                   // and the card is none the worse for it
CHECK(rig.card.state() == EmmcCard::State::Transfer);
CHECK(rig.ok(8, 0).data.size() == 512);         // the same CMD8, now for an MMC card's EXT_CSD
```

`emmc_card_switch_and_status`, added: `rig.ok(6, 0x03AF0100)` gives `R1b`,
`rig.card.ext_csd(175) == 1`, and `rig.ok(8, 0).data[175] == 1`; after `rig.card.power_on()`
byte 175 is 0 again.

`emmc_card_unknown_stops`: the CMD6 case becomes `stops(6, 0x03A20100, true, "CMD6")` (byte
162). The CMD5 case on a selected card stays; add `stops(55, 0, true, "CMD55")`.

`sdif_command_status_bits`, added: `Sdif(bus, diag).name()` is `sdif0`, `Sdif(bus, diag, "sdif1").name()`
is `sdif1`, and the empty controller's `r(0x24, 4)` is `0x00020000`: stable, no card. With a card, CMD8
sent before CMD1 gives status `0x8000` and error `0x0001`, as an empty socket does.

`pervasive_storage_controllers` (new): for `0x0110, 0x0114, 0x10A4, 0x10A8, 0x20A4, 0x20A8`:
reads 0, takes `0x200`, reads `0x200`, reads 0 after `reset()`. `0x0118` and `0x10AC` still
throw `UnmappedOffset` for read and write.

- [ ] **Step 2: Run them**: `bash $S/bt.sh emmc_card_not_an_sd_card emmc_card_switch_and_status emmc_card_unknown_stops sdif_command_status_bits pervasive_storage_controllers`.
  Expected: compile error for the new `Sdif` argument; with that added, failures at CMD8,
  byte 175 and `+0x110`.

- [ ] **Step 3: Implement.** In `command`, the three silences come before the check that the
  card is selected, and only for `State::Idle`. `power_on` clears byte 175 too. Pervasive: the
  six words join `is_storage` with the comment `// NSKBL: the SD controllers`.

- [ ] **Step 4: Run them again, and every `emmc_*`, `sdif_*` and `pervasive_*` test.** Expected: PASS.

- [ ] **Step 5: Documents.** `sdif-emmc.md`: the three silent commands and why (an SD or SDIO
  card would answer), byte 175. `pervasive.md`: the six words. STANDINS 39: the loader on the
  ARM reads the made-up CSD and EXT_CSD.

- [ ] **Step 6: Commit** `eMMC card: silent when asked for an SD card; erase group size`

### Task 2: the controllers on the ARM's bus, and the first read by the real loader

**Files:** Modify `src/machine/cmep_machine.h` (`sdif_ptr`), `src/machine/vita_machine.{h,cpp}`,
`tests/tests_machine.cpp`, `tests/tests_skbl.cpp`, `CMakeLists.txt`, `docs/STANDINS.md` (row 79),
`docs/hardware/{sdif-emmc,interconnect}.md`.

**Interfaces:**
- Consumes: `Sdif`'s name (Task 1).
- Produces: `armmap::sdif0 = 0xE0B00000, sdif1 = 0xE0C00000, sdif2 = 0xE0C10000`;
  `std::shared_ptr<Sdif> CmepMachine::sdif_ptr()`.
  In `tests_skbl.cpp`: `void Skbl::to_a9()` (all four cores have shown 0xA9, and every check of
  today's `to_the_end` except the stop) and
  `void Skbl::to_the_stop(const std::string& kind, const std::string& detail)` (runs on; the stop's
  kind equals, its detail begins with, what is given; the detail is printed to 60 characters).

- [ ] **Step 1: Write the failing test** `vita_machine_arm_reads_emmc` in `tests_machine.cpp`.
  A `MemoryBlockDevice` with a known sector 5 is attached (`m.cmep.attach_emmc`). Core 0 runs the
  sequence of `HostRig::select()`, then one CMD17 of sector 5 by ADMA2 (table at `0x40002000`,
  data at `0x40003000`), written with a small helper in the test,
  `void sd_command(arm::Prog& p, unsigned index, std::uint32_t argument, std::uint16_t mode, unsigned flags)`,
  that also clears the status. Checks: `End::Asleep`; the 512 bytes at `0x40003000` are the sector,
  read through both `m.arm_bus` and `m.cmep.bus`; `m.cmep.sdif().commands_run()` is the number sent.
  Then, each in a machine of its own:
  - no card attached: after CMD1 core 0 reads `+0x32` as 1, and the machine ends asleep;
  - the descriptor's target is `0x80000000`: `End::Stopped`, `report().kind == "sdif"`, and the
    first word there is still 0. The same for `0x1C000000`;
  - controllers 1 and 2: `+0x24` reads `0x00020000`; a read of `+0x40` stops.

- [ ] **Step 2: Run it.** Expected: `End::Stopped` with a bus fault at `e0b00008`.

- [ ] **Step 3: Implement** the mapping in `VitaMachine`'s constructor: controller 0 is the Cmep's
  object, so its DMA goes through the Cmep's bus; 1 and 2 are named `sdif1`, `sdif2`, have no
  card, and use the ARM's bus.

- [ ] **Step 4: Run it again.** Expected: PASS. (`Sdif::adma_deliver` checks every target on the
  Cmep's bus, which has neither of those memories, before it writes.)

- [ ] **Step 5: Split `to_the_end`.** `to_a9` runs to 0xA9, then in steps of 100 instructions
  until all four have shown it, at most 100 steps. `skbl_starts_secure_kernel` and
  `boot_for_digest` call `to_a9`. Rename `skbl_reaches_a9` to `kernel_starts` and
  `skbl_silent_a9` to `kernel_starts_silent`, in the code, `CMakeLists.txt` and
  `docs/boot/kernel-boot-loader.md`: these two go on with `to_the_stop`.

- [ ] **Step 6: Predict, then run the firmware.** Expected on both consoles:
  `to_the_stop("bus fault", "core 0: write of 4 bytes at e0000054")`. Both tests also listen to
  `Channel::Emmc` from 0xA9 on: at least one `CMD18`, and no command outside
  `{0, 1, 2, 3, 5, 6, 7, 8, 9, 13, 16, 18, 23, 55}`.
  Run: `kernel_starts kernel_starts_silent skbl_starts_secure_kernel run_command_real_to_a9`,
  side by side, with the firmware variables. Expected: PASS.

- [ ] **Step 7: STANDINS 79:** nothing is in the other two SD slots. **Whole suite** with
  firmware (`full.sh`) and without: all pass. **Commit** `eMMC from the ARM: the loader reads os0`

---

## Stage 2: the mailbox

### Task 3: the mailbox's other words

**Files:** Modify `src/hw/cmep/cmep_io.{h,cpp}`, `docs/hardware/cmep-io.md`, `docs/STANDINS.md`
(32, 46, 48, new 78). Test: `tests/tests_hw.cpp`.

**Interfaces:**
- Produces, on `Mailbox`:

```cpp
// Word 1, a second channel beside word 0: +0x04 to the ARM, +0x14 to the Cmep.
std::uint32_t second_to_arm() const;
std::uint32_t second_from_arm() const;
std::function<void(bool)> on_second_message_line;  // high while +0x04 is not 0
std::function<void(bool)> on_second_request_line;  // high while +0x14 is not 0
```

- [ ] **Step 1: Write the failing test** `mailbox_second_word`, `m` from the Cmep's side and `arm`
  from the ARM's:

```cpp
m.write(0x04, 4, 0x8001);
CHECK(m.read(0x04, 4) == 0x8001 && arm->read(0x04, 4) == 0x8001 && message == std::vector<bool>{true});
m.write(0x04, 4, 0x0003);                              // the Cmep replaces the word
CHECK(arm->read(0x04, 4) == 3 && message.size() == 1);
arm->write(0x04, 4, 1);                                // the ARM clears what it has taken
CHECK(m.second_to_arm() == 2 && message.size() == 1);
arm->write(0x04, 4, 2);
CHECK(m.second_to_arm() == 0 && message == (std::vector<bool>{true, false}));
arm->write(0x14, 4, 0x40100000);                       // any bit asks, not only bit 0
CHECK(request == std::vector<bool>{true} && m.read(0x14, 4) == 0x40100000);
arm->write(0x14, 4, 1);                                // the ARM's writes add up
m.write(0x14, 4, 0x40100000);                          // only what the Cmep has read goes
CHECK(arm->read(0x14, 4) == 1 && request.size() == 1);
m.write(0x14, 4, 1);
CHECK(m.second_from_arm() == 0 && request == (std::vector<bool>{true, false}));
m.write(0x04, 4, 7);  m.write(0x44, 4, 0xFFFFFFFF);    // each side takes back its own word
arm->write(0x14, 4, 7);  arm->write(0x54, 4, 0xFFFFFFFF);
CHECK(m.second_to_arm() == 0 && m.second_from_arm() == 0 && !message.back() && !request.back());
m.write(0x00, 4, 0x101);  m.write(0x40, 4, 0xFFFFFFFF);
CHECK(m.to_arm() == 0);
```

  Then: a Cmep reset with both words 1 set clears `+0x04` and drops its line, and leaves `+0x14`
  and its line; `reset()` clears both. Word 0's lines and `writes()` do not move in any of this.

  Words 2 and 3, accepted and without effect: from the Cmep `0xFFFFFFFF` to `+0x48`, `+0x4C`;
  from the ARM `0xFFFFFFFF` to `+0x58`, `+0x5C` and 0 to `+0x18`, `+0x1C`. `UnmappedOffset` for:
  any other value there; writes to `+0x08` and `+0x0C` from either side; reads of `+0x08`, `+0x0C`, `+0x18`, `+0x1C` and `+0x40` to `+0x5C` from either
  side; `+0x40`, `+0x44`, `+0x50` written by the ARM; `+0x54` written by the Cmep; sizes 1 and 2.
  `mailbox_arm_side` loses `0x04` and `0x14` from its list of unknown offsets;
  `mailbox_arm_words` keeps its two `+0x40` refusals.

- [ ] **Step 2: Run** `mailbox_second_word mailbox_arm_words mailbox_arm_side`. Expected: compile
  error for `on_second_message_line`, then failures at `+0x04`.
- [ ] **Step 3: Implement.** `+0x44` and `+0x54` clear the bits written as ones.
- [ ] **Step 4: Run them again.** Expected: PASS.
- [ ] **Step 5: Documents.** `cmep-io.md`: the table of the design, words 2 and 3, `+0x40`.
  STANDINS: 32 (the words and what is left), 46 (`+0x40` clears the Cmep's word 0, a reading of the
  pattern), 48 (word 1's rules; interrupt 201 is seen, channel 9 from the run), 78 (words 2 and 3
  are only cleared).
- [ ] **Step 6: Commit** `Mailbox: the second channel`

### Task 4: its interrupts, and the first modules

**Files:** Modify `src/machine/cmep_machine.cpp`, `src/machine/vita_machine.cpp`,
`tests/tests_machine.cpp`, `tests/tests_skbl.cpp`, `docs/hardware/arm-mpcore.md` (interrupt numbers).

**Interfaces:** Consumes `Mailbox` of Task 3. Produces nothing new.

- [ ] **Step 1: Write the failing test** `vita_machine_second_mailbox`, modelled on
  `vita_machine_mailbox_interrupt` and `machine_int8_wakes_sleeper`. The Cmep sleeps with only
  channel 9 enabled; core 0 writes `0x40101` to `+0x14` and sleeps with interrupt 201 enabled.
  The Cmep's handler reads `+0x14`, writes it back there, and writes 5 to `+0x04`; core 0's handler
  keeps the interrupt's number and the word, and clears the word. Checks: `End::Asleep`, not
  stopped; the Cmep saw `0x40101` once; core 0 got number 201 and word 5 once; both words are 0. The
  same digest at slices of 1, 256 and 4096.
- [ ] **Step 2: Run it.** Expected: the machine ends asleep with the Cmep never woken.
- [ ] **Step 3: Implement.** The ARM's mailbox window becomes `0x60` bytes. `on_second_request_line`
  drives `cpu.set_irq(9, level)`, `on_second_message_line` drives the interrupt controller's
  `kMailboxInterrupt + 1`.
- [ ] **Step 4: Run it again, with every `vita_machine_*` and `machine_*` test.** Expected: PASS.
- [ ] **Step 5: Predict, then run the firmware.** Expected on both consoles:
  `to_the_stop("bus fault", "core 0: write of 4 bytes at e3320100")`. `kernel_starts` then has two
  module lines, `ScePsp2BootConfig` and `SceSysmem`, found with

```cpp
// The names of the modules reported as started on port 1, in order. A report is a line
// "[Name   ]:..." with " OK" in it; its text is the firmware's and is not repeated here.
std::vector<std::string> Skbl::modules_started();
```

  and `kernel_starts_silent` has none and has printed nothing.
- [ ] **Step 6: Whole suite** with and without firmware. **Commit** `The kernel's first modules start`

---

## Stage 3: the blocks that are only set up

### Task 5: timers, VFP interrupt registers, DMA controller 4

**Files:** Create `src/hw/soc/idle_timer.{h,cpp}`. Modify `CMakeLists.txt`,
`src/machine/vita_machine.{h,cpp}`, `docs/hardware/{timers,dmac,cortex-a9}.md`, `docs/STANDINS.md`
(72, new 80-82). Test: `tests/tests_hw.cpp`, `tests/tests_machine.cpp`, `tests/tests_skbl.cpp`.

**Interfaces:**
- Produces:

```cpp
// A timer nobody has started yet: it can be cleared and nothing else.
class IdleTimer : public Device {
public:
    // `zeros`: the offsets that take 0. `interrupt`: the one that takes 3, which clears the
    // timer's interrupt. `name` is a literal.
    IdleTimer(const char* name, Diagnostics& diag, std::vector<Addr> zeros, Addr interrupt);
```

  `armmap::vfp_interrupts = 0xE3320000, long_timer0 = 0xE20B1000, word_timer0 = 0xE20B7000`.

- [ ] **Step 1: Write the failing tests.**
  `idle_timer_only_clears`: with zeros `{0x00, 0x1C}` and interrupt `0x18`: 0, 0 and 3 are taken.
  A write of `0x2F34500D` to `+0x1C` stops with kind `unknown timer setting` and a detail that has the
  name, `0x0000001c` and `0x2f34500d`; so does 0 or 1 to `+0x18`. Every read, an offset not listed, and
  sizes 1 and 2 throw `UnmappedOffset`.
  `vita_machine_set_up_blocks`, through `m.arm_bus`: for n in 0-4, page `long_timer0 + 0x1000 * n` takes
  0 at `00 04 08 0C 10 14 1C` and 3 at `18`; for n in 0-6, page `word_timer0 + 0x1000 * n` takes 0 at
  `00 04 08 0C` and 3 at `14`; for n in 0-3, page `vfp_interrupts + 0x1000 * n` takes `0x87` at `000` and
  1 at `100`; `0xE0400000` takes `0xFFFF` at `904` and 0 at `90C 914 91C`. Refused: reads of any of
  these, `vfp_interrupts + 0x200`, `vfp_interrupts + 0x4000`, `0xE0400900`, `0xE0400000`, and the pages
  `0xE20BE000` and `0xE20BF000`. Long timer 5 still counts (`vita_machine_timer` passes unchanged).
- [ ] **Step 2: Run them.** Expected: compile error, then the writes refused.
- [ ] **Step 3: Implement.** Names `long timer 0`-`long timer 4`, `word timer 0`-`word timer 6`,
  `vfp interrupts 0`-`vfp interrupts 3`; the last are `RegisterList`s, write-only; the DMA gates join
  the `dmac 4` list.
- [ ] **Step 4: Run them again.** Expected: PASS.
- [ ] **Step 5: Predict, then run the firmware.** Expected:
  - `kernel_starts`: `to_the_stop("bus fault", "core 0: read of 4 bytes at e5800040")`, and
    `modules_started()` is `ScePsp2BootConfig, SceSysmem, SceExcpmgr, SceKernelIntrMgr,
    SceKernelBusError, SceSystimer, SceSblACMgr, SceKernelThreadMgr, SceKernelDmacMgr,
    SceSblSmschedProxy, SceSblAuthMgr, SceProcessmgr, SceIofilemgr, SceKernelModulemgr`.
  - `kernel_starts_silent`: `to_the_stop("unknown timer setting", "core 3: long timer 5: offset 0x00000008 written while it runs")`;
    nothing printed. From the `Channel::Mmio` lines after 0xA9 the first of each of these comes in this
    order: `W32 e3320100 00000001`, `W32 e20b101c 00000000`, `W32 e0400904 0000ffff`,
    `W32 e3320000 00000087`.
- [ ] **Step 6: Documents.** The register tables with what is taken; `cortex-a9.md` gets the VFP
  interrupt registers (a page a core, source psp2 and the wiki). STANDINS: 72 (controller 4's gates),
  80 (VFP exceptions are not trapped), 81 (timers that cannot be started), 82 (controller 4 raises no
  interrupt). **Whole suite** with and without firmware.
  **Commit** `The kernel's 13 core modules start`

### Task 6: the same run at the new end, and the documents

**Files:** Modify `tests/tests_skbl.cpp`, `CMakeLists.txt`, `README.md`,
`docs/boot/kernel-boot-loader.md`, `docs/superpowers/specs/2026-12-21-vitaemu-design.md` (milestone 6
row), `docs/superpowers/specs/2026-12-22-emmc-from-the-arm-design.md` (status). Create
`docs/boot/kernel-start.md`.

**Interfaces:** Consumes `to_a9`, `to_the_stop`, `modules_started`.

- [ ] **Step 1: Extend the digests.** `keep_digest` adds, for a run that went to the stop, a line
  `end: <kind>: <detail>`, one line for each processor with its instruction count, and the machine's
  clock. `skbl_repeatable`, `skbl_slice_16`, `skbl_slice_4096` and `skbl_fresh` go to the default
  console's stop; `skbl_slice_1` stays at 0xA9. `skbl_same_run` compares the four whole with
  `kernel_starts`, and `skbl_slice_1` with the part before `end:`, which must hold all four cores' 0xA9.
- [ ] **Step 2: See it fail**: change one digit of `build/digests/skbl_slice_16.txt` after its `end:`
  and run `skbl_same_run` with `VITAEMU_DIGEST_DIR` set. Expected: a failure naming `skbl_slice_16`.
- [ ] **Step 3: `run_command_real_to_a9`**: without `--until`, the stop line names `e5800040` and the
  fourteen names come in order in `arm0: uart: ` lines.
- [ ] **Step 4: Timeouts.** `kernel_starts` and `kernel_starts_silent` get 900 s like the other slow
  ones. **Whole suite** with and without firmware; note the time with firmware (it was about 100 s).
- [ ] **Step 5: By hand, in Release, side by side**: both test consoles with
  `vitaemu run`, exit status 0 and the predicted stops; `--arm-slice 1` on the default one in the
  background, with the same instruction counts; the image file's SHA-256 the same before and after.
- [ ] **Step 6: Documents.** `kernel-start.md`: what happens from 0xA9 to the first thread, each
  statement marked seen or psp2, the module order, the two ends, the tests. `kernel-boot-loader.md`:
  "What runs today" ends at 0xA9 and points there. README: how far the boot gets, and why the run
  stops. Parent design: milestone 6's storage part is done. Design: status "built".
- [ ] **Step 7: Commit** `eMMC from the ARM: complete`

## Final review

By the author, in this session, over `git diff master..emmc-arm`: the design line by line, the five
Review Focus lines, a search for firmware text and byte strings, the diff read once more for
comments that say less than the code. Findings that matter get a failing test first. Then
superpowers:finishing-a-development-branch.
