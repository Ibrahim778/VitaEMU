# Milestone 4 stage 3: interrupt controller, Cmep handshake, 0x89. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the
> main session (the user's decision). No implementer or reviewer agents, and the final
> whole-branch review is done in the session too. Subagents only for work that can really
> run in parallel. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** the unmodified 3.65 SKBL starts the real `secure_kernel` through hardware and
hands over to the non-secure world: progress code `0x89` from all four cores, on both
test consoles. The host-side stand-in for the ARM is deleted.

**Architecture:** three new devices (interrupt controller, Cmep controller, long timer)
and the ARM's side of the existing mailbox on the ARM bus; settings blocks as register
lists; one new rule in `VitaMachine` about when an ARM slice ends.

**Tech Stack:** C++20, MSVC, the existing `Bus`/`Device`/`Diagnostics`/`VitaMachine`.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-4-arm-design.md`

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents,
  logs, tests, commit messages or chat. Text the firmware prints counts as firmware.
- No guest patching beyond STANDINS 6. No silent tolerance: an unmapped access, unknown
  register or unknown device function stops the run.
- Every hardware assumption gets a row in `docs/STANDINS.md`, from number 73 on.
- Traces never show key-bearing values: `0xE04E0000`-`0xE04E03FF` is masked.
- psp2 is read for facts, never copied.
- Commit at the end of each task on `m4-stage3`; never push.
- The suite passes with and without the firmware variables.

## What the trace showed (2026-12-22)

A throwaway probe answered every device access after `0x88`. It is not kept; the facts
are. On both consoles the real code went on to `0x89` and through the non-secure loader
to `0xA7`.

- **Mailbox.** An ARM write to `+0x10` sets bits. SKBL writes the shared buffer's address
  and then 1, and `secure_kernel` reads the two together; with a write that replaces the
  word the handshake never ends. An ARM write to `+0x00` clears the bits written as ones.
- **Cmep controller.** `+0x00` = 1, then 0, read back 0; `+0x04` read once, bit 31 set.
- **Order.** Image address, 1, acknowledged; `0x101`; shared buffer; `0x102`; request
  `0x80A01` (revocation list), reply 1; `0x80901`, reply 1; `0x1001`, no reply.
- **`secure_kernel`** writes Bigmac `+0x104` (0, 1 and 3) around the revocation list, and
  eight words to `0xE04E0360`.
- **Interrupt controller.** Every core programs it, first from SKBL and core 0 again from
  a TrustZone module. Interrupts 33, 135 and 200 are enabled. None is taken.
- **Long timer 5** `+0x00` is read 12 times by core 0; `+0x04` never.
- **The rest** is settings: DMA controller resets, gates and error words, GRAB words,
  firewall region 3 (read back), PL310 `+0x7B0` and `+0x7FC`.
- **Core 0 reaches `0xA7`** with `--arm-slice 1`, 4096 and `--arm-fresh` too.

**Predictions for the real devices.** Both consoles show `0x89`, then `0xA1`-`0xA7`. The
default console then stops at a read of `0x77F00000`, for which it has no memory. The
`--dip 32` console shows `0xA8` and `0xA9` and stops at a write to pervasive `+0x110`.
Both stops belong to stage 4.

## Review Focus

1. A guest that resets the Cmep and posts an address with no loader image there: word 2
   (refused) for the ARM and a line saying why, not a host exception.
2. An interrupt raised for a core asleep in `wfi`: it wakes, whatever the slice.
3. Non-secure code reading or writing a secure interrupt's settings: reads 0, changes
   nothing.
4. An end-of-interrupt for an interrupt that is not active: a stop that names it.
5. `vitaemu run --arm-script`, which no longer exists: refused as an unknown option.

## Tasks

### Task 1: A core can end its slice, and the slice rule with the Cmep awake

**Files:** `src/cpu/arm/arm_core.{h,cpp}`, `src/machine/vita_machine.{h,cpp}`; tests in
`tests/tests_arm.cpp`, `tests/tests_machine.cpp`.

**Produces:** `void ArmCore::end_run()`: from inside this core's run (a device it is
accessing), the run ends after the current instruction with `Budget`; `std::logic_error`
outside a run. `void VitaMachine::wake_ends_slice()` (private): calls it on the ARM core
that is running, if one is. `Picoseconds VitaMachine::now() const`: the running
processor's own time, or the machine's between slices.

**Rule:** `arm_slice` applies only while nothing else is awake. With the Cmep awake a
lone ARM core runs `kSharedSlice` = 256, so what it sees of the Cmep does not depend on
the option. An ARM access that wakes another processor ends the slice.

- [ ] Tests, seen failing: `arm_end_run` (a device calls it on a write: the write is
  counted, the next instruction is not run, reason Budget; in an IT block the block is
  finished; `std::logic_error` outside a run); `vita_machine_slice_with_cmep_awake` (an
  ARM core polling memory the Cmep writes: the same digest at slices 1, 16, 256, 4096).
- [ ] Implement; the two tests and every `arm_*` and `vita_machine_*` pass; commit.

### Task 2: Mailbox from the ARM's side, and the Cmep controller

**Files:** `src/hw/cmep/cmep_io.{h,cpp}`, create `src/hw/soc/cmep_control.{h,cpp}`,
`src/machine/vita_machine.{h,cpp}`, `src/machine/run_command.cpp`; tests in
`tests_hw.cpp`, `tests_machine.cpp`.

**Produces:**
- `Mailbox::arm_post(value)` ORs. `std::shared_ptr<Device> Mailbox::arm_side()`: reads
  `+0x00` and `+0x10`; a write to `+0x00` clears bits, to `+0x10` sets them.
  `std::function<void(bool)> on_message_line`: high while the Cmep's word is not 0.
- `class CmepControl : public Device` (`0xE0010000`, ARM side): `+0x00` takes 1 (hold)
  and 0 (release), anything else stops; reads back. `+0x04` reads the boot status.
- `std::function<void(CmepMachine&)> VitaMachine::first_loader`: what the boot ROM does
  with a posted address. It throws `FormatError` or `Stage0Error` for an image it
  refuses: then the Cmep's word is 2, an event says why, and the Cmep stays held.
- Hold: `cmep_reset()` and the Cmep does not run. Release: boot status `0x80000005`,
  waiting. A posted word with bit 0 set while waiting: `first_loader` runs, the Cmep
  goes. No `first_loader` set: a stop.

- [ ] Tests, seen failing: `mailbox_arm_side`, `cmep_control_registers`,
  `vita_machine_cmep_handshake` (made-up kernel and an ARM program that resets the Cmep,
  posts, takes 1, `0x101`, posts the buffer in two writes, takes `0x102`, sends one
  request and takes the answer; the same digest at slices 1, 256 and 4096),
  `vita_machine_cmep_image_refused` (Review Focus 1; and with no `first_loader`).
- [ ] Implement; tests pass; STANDINS 46 and 48 rewritten; commit.

### Task 3: The interrupt controller

**Files:** create `src/hw/arm/gic.{h,cpp}`; tests in `tests_hw.cpp`.

**Produces:** `class Gic`: `Gic(Diagnostics&)`; `struct Who { unsigned core; bool secure; }`
and `std::function<Who()> who`; `std::shared_ptr<Device> cpu_interface()` (`0x1A000100`),
`distributor()` (`0x1A001000`); `void set_line(unsigned id, bool level)` for 32-255,
level-sensitive; `std::function<void(unsigned core, ArmLine, bool)> on_line`; `reset()`;
`std::function<void(const std::string&)> on_trace`.

GICv1 with security extensions, four CPU interfaces, 256 interrupts, type register
`0xFC67`, five priority bits. Offsets: CPU `+0x00 +0x04 +0x08 +0x0C +0x10 +0x14 +0x18
+0x1C`; distributor `+0x000 +0x004 +0x080.. +0x100.. +0x180.. +0x400.. +0x800.. +0xF00`.
Everything else stops the run. Secure and non-secure views as the architecture gives
them; interrupts 0-31 have their settings once per core.

- [ ] Tests, seen failing: `gic_registers` (reset values, sizes, offsets that stop),
  `gic_views` (Review Focus 3; priority and mask as each world sees them),
  `gic_delivery` (enable, group, target, priority, mask; FIQ or IRQ; acknowledge, end,
  the line falls and rises), `gic_preemption` (binary point, nesting, running priority),
  `gic_sgi` (three filters, source core in the acknowledge, both worlds),
  `gic_special_ids` (1022, 1023, acknowledge control), `gic_bad_end` (Review Focus 4).
- [ ] Implement; tests pass; page `docs/hardware/arm-mpcore.md`; STANDINS rows; commit.

### Task 4: Interrupts in the machine

**Files:** `src/machine/vita_machine.{h,cpp}`, `src/core/diagnostics.{h,cpp}`,
`src/machine/run_command.cpp`, `tools/vitaemu/main.cpp`; tests in `tests_machine.cpp`.

**Produces:** `Gic& VitaMachine::gic()`; `Channel::Irq`, `--trace irq`. The core and its
world come from the running core; the mailbox's message line is interrupt 200. A line
raised for another core ends the slice (Task 1).

- [ ] Tests, seen failing: `vita_machine_sgi_wakes` (Review Focus 2: core 0 sends to core
  1, asleep in `wfi`; handler acknowledges and ends; same digest at slices 1 and 4096),
  `vita_machine_mailbox_interrupt` (the Cmep's word arrives as an FIQ, in the monitor's
  vectors), `vita_machine_gic_worlds` (one core in each world reads its own view).
- [ ] Implement; tests pass; commit.

### Task 5: Long timer 5

**Files:** create `src/hw/soc/long_timer.{h,cpp}`; `src/machine/vita_machine.cpp`; tests
in `tests_hw.cpp`, `tests_machine.cpp`.

**Produces:** `class LongTimer : public Device`: `LongTimer(const char* name,
Diagnostics&, std::function<Picoseconds()> now)`. Count `+0x00`/`+0x04` read and write,
limit `+0x08`/`+0x0C` and control `+0x1C` write. Control `0x2F345008` stops the count,
`0x2F34500D` runs it at 1 MHz; any other value stops the run, and so does a limit that
is not all ones when it is started.

- [ ] Tests, seen failing: `long_timer_counts`, `vita_machine_timer` (a core's two reads
  differ by the instructions between them; a program that waits for a count is not a
  stuck wait).
- [ ] Implement; tests pass; page and row; commit.

### Task 6: The remaining settings

**Files:** `src/hw/arm/pl310.cpp`, `src/hw/soc/pervasive.cpp`, `src/hw/cmep/bigmac.{h,cpp}`,
`src/machine/vita_machine.cpp`; tests in `tests_hw.cpp`, `tests_secure.cpp`,
`tests_machine.cpp`.

- PL310 `+0x7B0`, `+0x7FC`: operations, over at once.
- Pervasive resets `+0x1050`-`+0x1068` and gates `+0x2050`-`+0x2068`.
- Bigmac `+0x104`: 0 to 3 kept and read back; anything else stops.
- Register lists: DMA controllers 0-6 (`0xE3000000 0xE3010000 0xE5000000 0xE5010000
  0xE0400000 0xE0410000 0xE50C0000`) `+0x100 +0x104`, controller 4 `+0x800 +0x804 +0x924
  +0x92C +0x934 +0x93C` instead; DMAC 5 keyring `0xE04E0000`: `+0x400 +0x404` for the
  ARM, `+0x360`-`+0x37C` for the Cmep; GRAB `+0x880 +0x980 +0xA80 +0xB80 +0x80C +0x90C
  +0xA0C +0xB0C`; firewall LPDDR0 `+0x4A0`-`+0x4AC` read and write.
- Compat RAM, 2 MiB at `0x1C000000`, ARM only.

- [ ] Tests, seen failing: extend `pl310_registers`, `pervasive_skbl_registers`,
  `vita_machine_soc_map`, `vita_machine_memory_map`; new `bigmac_memory_mode`,
  `vita_machine_dmac_keyring_masked`.
- [ ] Implement; tests pass; pages and rows; commit.

### Task 7: The stand-in goes

**Files:** delete `src/machine/arm_standin.{h,cpp}`; `run_command.{h,cpp}`,
`tools/vitaemu/main.cpp`, `tests/tests_machine.cpp`, `tests/vitaemu_options.cmake`,
`CMakeLists.txt`.

- [ ] `vitaemu_rejects_unknown_options` expects `--arm-script` to be refused; seen
  failing.
- [ ] Delete it, its option and its tests. What they covered: the made-up handshake is
  Task 2's, the real one Task 8's; `secure_kernel_refuses_wrong_state` and
  `secure_kernel_refuses_wrong_flags` stay, driven by a helper in the test file.
- [ ] Suite passes; STANDINS 47 and 49 removed; commit.

### Task 8: The real loader to 0x89 and beyond, and the documents

**Files:** `run_command.h` (`kLastKnownProgress` = `0xA7`), `tests/tests_skbl.cpp`,
`tests/tests_machine.cpp`, `docs/boot/kernel-boot-loader.md`, `docs/boot/secure-kernel.md`,
`docs/hardware/*`, `docs/STANDINS.md`, `README.md`, the design.

- [ ] Tests on the firmware: `skbl_starts_secure_kernel` (the messages in order, replies
  1, interrupt channel 8 the only one enabled, slot 0x50E locked, both words empty, the
  Cmep asleep); `skbl_reaches_89` (both consoles: codes in order from each core, every
  core non-secure at the stop, the predicted stops); the digest tests run to the stop, so
  slices and `--arm-fresh` cover the handshake; `run_command_real_to_a7`.
- [ ] Compare with the predictions above; a difference is a finding and is written down.
- [ ] Documents; full suite with and without the firmware; Release timing; commit.
