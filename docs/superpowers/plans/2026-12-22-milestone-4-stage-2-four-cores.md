# Milestone 4 stage 2: four ARM cores run SKBL to 0x88 — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task (user decision: native execution). Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `vitaemu run` takes Sony's unmodified 3.65 secure kernel boot loader (SKBL) from 0x83 to progress code 0x88 on all four ARM cores, the same way every time.

**Architecture:** Three more patches give each Unicorn instance its own core number, an event register, and reports of cache and translation maintenance. `ArmCore` exposes those; `VitaMachine` runs all four cores, one instruction at a time while two or more are awake, and passes events and maintenance between them. The remaining devices are mostly explicit lists of registers in one shared class.

**Tech Stack:** C++20, MSVC (Visual Studio 2022's bundled CMake), Unicorn at commit `7c5db94` plus `third_party/unicorn/*.patch`, the existing `Bus`/`Device`/`Diagnostics`/`Scheduler`.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-4-arm-design.md`, stage 2 row and "Corrected for stage 2". Evidence: `.superpowers/research/m4-stage2-trace.md` (every access from 0x83 to 0x88 on both consoles), `m4-stage2-carry.md`, `m4-kbl-inventory.md` in the same folder.

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware (its serial text included) in the repository, documents, logs, tests, commit messages or chat. Real-firmware tests read `VITAEMU_KEYS` and `VITAEMU_FW_365` and exit 77 without them.
- No guest patching beyond STANDINS 6. An access to an unmodelled address, register offset or system register stops the run with the core and pc.
- Every assumption about hardware gets a row in `docs/STANDINS.md` (next free number: 64).
- Only `src/cpu/arm/` includes `<unicorn/unicorn.h>`; nothing outside the patches uses Unicorn's private headers. Fields added to `CPUARMState` go after the vector registers (README, patch 0004: alignment).
- Same inputs and settings give the same run, instruction for instruction. No host time enters.
- psp2 is an AI-assisted reconstruction: no code or data copied from it; where the firmware disagrees, the firmware wins and `docs/boot/kernel-boot-loader.md` says so.
- Every build and test call runs under a hard timeout and opens no dialog. Build: `"C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe" --build build --config Debug --target vitaemu_tests`. One test: `build/Debug/vitaemu_tests.exe <name>` (0 pass, 77 skipped). The whole suite: `ctest.exe` beside that `cmake.exe`, `--test-dir build -C Debug -j 6`.
- New tests go into the `foreach` list in `CMakeLists.txt` and the file's `register_*` function. ARM test programs are hand-assembled words with one comment per instruction.
- Work on branch `m4-stage2`. The commit step of each task is done only if the user has approved commits for this stage. Never push.

## Review Focus

1. An event sent before anyone waits (`sev`, then `wfe` on another core): the `wfe` returns at once; the core does not sleep through its own wake-up. Pinned by `arm_wfe_event_register` (Task 2) and `vita_machine_sev_wakes` (Task 5).
2. All four cores asleep in `wfe` with nobody left to signal (a guest deadlock): the run ends as `Asleep` and the message names each core and its pc; it does not hang or report success. Pinned by `vita_machine_deadlock_reported` (Task 5).
3. One core waits for a register that never changes while another computes for ever: the run still ends with a stuck-wait stop naming both. Pinned by `diag_stuck_wait_bounded` (Task 4).
4. Code replaced by another core or through the scratch buffer's other address, then invalidated as the architecture asks: every core runs the new code. Pinned by `vita_machine_code_rewritten` (Task 5).
5. A mistyped option (`--arm-frseh`): a usage error, not a run that silently skipped the check. Pinned by `vitaemu_rejects_unknown_options` (Task 7).

## Files

| File | Responsibility after this stage |
|---|---|
| `third_party/unicorn/0005-a9-identity.patch` | core number, SCTLR fixed bits, two preload-engine registers |
| `third_party/unicorn/0006-events.patch` | event register, `wfe`, `sev` |
| `third_party/unicorn/0007-maintenance.patch` | reports of invalidates; dropping code and translations |
| `src/cpu/arm/arm_core.{h,cpp}` | the only user of those |
| `src/machine/vita_machine.{h,cpp}` | four cores: release, turns, events, maintenance |
| `src/hw/register_list.{h,cpp}` (new) | a device that is nothing but a list of registers |
| `src/hw/soc/{pervasive,ddrc}.*`, `src/hw/arm/pl310.*` | the offsets SKBL adds |
| `tests/tests_arm.cpp`, `tests_machine.cpp`, `tests_hw.cpp`, `tests_m3.cpp`, `tests_skbl.cpp` | tests, by layer |

---

### Task 1: Each core knows its number; SCTLR and the preload engine as on a Cortex-A9

**Files:**
- Create: `third_party/unicorn/0005-a9-identity.patch`
- Modify: `third_party/unicorn/README.md`, `src/cpu/arm/arm_core.cpp`, `tests/tests_arm.cpp`, `docs/hardware/cortex-a9.md`, `docs/STANDINS.md`

**Interfaces:**
- Produces (patched `unicorn.h`): `uc_err uc_vita_system(uc_engine*, int core)` in place of the one-argument form; `UC_ERR_ARG` unless 0-3.
- `ArmCore`'s header does not change: `index` now reaches the guest.

Values: MPIDR (`p15,0,c0,c0,5`) = `0x80000000 | index`. SCTLR, secure and non-secure copies: bits `0x00C50078` are one after any write. `p15,0,c11,c2,1` accepts writes and does nothing; `p15,0,c11,c0,2` reads 0 (idle, nothing queued). All other `p15,0,c11` coordinates stay "unmodelled" except PLEUAR.

- [ ] **Step 1: Write the failing tests** in `tests/tests_arm.cpp`:
  - `arm_core_number`: for index 0-3, `mrc p15,0,r0,c0,c0,5` gives `r0 == 0x80000000 | index`, before and after `reset()`.
  - `arm_sctlr_fixed_bits`: after `mcr p15,0,r0,c1,c0,0` with `r0 == 0`, reading back gives `0x00C50078`, and `sysreg(15,0,1,0,0,true)` agrees; the same for the non-secure copy, written with SCR.NS set from Monitor mode. Writing `0x20005805` reads back `0x20C5587D`.
  - `arm_mmu_large_page`: page tables with a 64 KiB large page (descriptor `base | 0x941D`, repeated 16 times), access-flag model on, SCTLR written without the fixed bits; a store at page offsets `0x0`, `0x3FFC`, `0x4000`, `0xFFFC` reaches RAM and no exception is taken.
  - `arm_preload_engine_idle`: the write and the read above run, the read gives 0; `mcr p15,0,r0,c11,c3,0` still stops as "unmodelled system register".
- [ ] **Step 2: Run them; expect FAIL** (`arm_core_number` for 1-3, `arm_mmu_large_page` with a data abort at `0x4000`).
- [ ] **Step 3: Write the patch.** Core number through `cpu->mp_affinity`. The fixed bits in `sctlr_write`, only in system mode, before the "nothing changed" comparison. The two registers in `vita_a9_cp_reginfo`.
- [ ] **Step 4: Run all `arm_*` tests; expect PASS.** `arm_unmodelled_sysreg_stops` may list one of the two coordinates as unmodelled: move that line to the new test.
- [ ] **Step 5: Documents.** README section for the patch; `cortex-a9.md`: the three register groups. STANDINS: MPIDR's cluster number 0 is assumed; the preload engine is always idle (row 53 changes too). Check the operation's name for `c11,c2,1` in ARM's Cortex-A9 TRM before writing it down.
- [ ] **Step 6: Commit** (`ArmCore: core numbers, SCTLR's fixed bits, an idle preload engine`).

### Task 2: `wfe`, `sev` and the event register

**Files:**
- Create: `third_party/unicorn/0006-events.patch`
- Modify: `third_party/unicorn/README.md`, `src/cpu/arm/arm_core.{h,cpp}`, `tests/tests_arm.cpp`, `docs/hardware/cortex-a9.md`, `docs/STANDINS.md`

**Interfaces:**
- Produces (`ArmCore`):

```cpp
// Sets the event register: what a sev on any core does to this one. A core asleep at
// a wfe goes on at its next run, and the register is clear again.
void signal_event();
// Called from inside run when the guest runs sev, which has already set this core's
// own event register. The run ends after the sev (Budget).
std::function<void()> on_sev;
```

- `run` after `wfe`: with the event register set, clears it and goes on in the same run; otherwise `Sleep` (the `wfe` is counted) until `signal_event()`, or an interrupt line that is high **and unmasked** in CPSR. `wfi` keeps its rule (a line, masked or not) and ignores events. `halted()` is true for both. `reset()` clears the register.

- [ ] **Step 1: Write the failing tests** in `tests/tests_arm.cpp`:
  - `arm_wfe_event_register`: `wfe` with nothing set: `Sleep`, 1 cycle, then `Sleep` with 0 cycles however often it is run; after `signal_event()` it runs the next instruction. `signal_event()` first: the `wfe` does not sleep, and a second `wfe` does. Two signals count as one. `reset()` forgets a signal.
  - `arm_sev_reported`: `sev; add; add` with `run(3)`: returns 1 cycle, `on_sev` called once; `sev; wfe; add` on one core never sleeps.
  - `arm_wfe_encodings`: ARM `0xE320F002`/`0xE320F004`, conditional `0x1320F002` (`wfene`) with Z set (goes on, no sleep) and clear (sleeps), Thumb `0xBF20`/`0xBF40`, Thumb-2 `0xF3AF8002`/`0xF3AF8004`, and `it ne; wfene` both ways.
  - `arm_wfe_interrupts`: asleep at `wfe`: IRQ high with CPSR.I set does not wake it; with I clear it wakes and the next instruction is at the IRQ vector; the same for FIQ and F.
- [ ] **Step 2: Run them; expect FAIL.**
- [ ] **Step 3: Write the patch and the wrapper.** `HELPER(wfe)` halts as `wfi` does unless the event flag in `CPUARMState` is set. `sev` becomes a helper in both translators' hint decoding, sets the flag and calls the existing trace callback with a new kind `UC_VITA_TRACE_SEV`. New `uc_vita_set_event(uc_engine*)`.
- [ ] **Step 4: Replace the old "wfe does not sleep" block** at the end of `arm_lines_and_sleep` (the new tests cover it) and the header's last sentence about `wfe`. Run all `arm_*` tests; expect PASS.
- [ ] **Step 5: Documents.** STANDINS 52 is rewritten: only `sev` sets the event register, no other event source is modelled; a line raised and lowered between two runs still wakes nothing.
- [ ] **Step 6: Commit** (`ArmCore: wfe sleeps, sev signals`).

### Task 3: Maintenance: a core drops what the guest invalidates

**Files:**
- Create: `third_party/unicorn/0007-maintenance.patch`
- Modify: `third_party/unicorn/README.md`, `src/cpu/arm/arm_core.{h,cpp}`, `tests/tests_arm.cpp`, `docs/hardware/cortex-a9.md`, `docs/STANDINS.md`

**Interfaces:**
- Produces (`src/cpu/arm/arm_core.h`):

```cpp
struct ArmMaintenance {
    enum class What { Code, Translations } what = What::Code;
    std::optional<Addr> line;  // Code only: physical address of a 32-byte line; none: everything
};
// Drops it on this core. Not from inside this core's own run.
void apply(const ArmMaintenance& maintenance);
// The guest invalidated something for every core. This core has dealt with its own copy.
// Called from inside run, between two instructions.
std::function<void(const ArmMaintenance&)> on_shared_maintenance;
// Checking mode: every run starts with no translated code and no address translations.
void set_fresh(bool on);
```

What each operation does:

| Operation | `p15,0,` | This core | Reported as shared |
|---|---|---|---|
| ICIALLU | `c7,c5,0` | drop all code | no |
| ICIALLUIS | `c7,c1,0` | drop all code | yes, everything |
| ICIMVAU | `c7,c5,1` | drop the line | yes, the line |
| TLBI, inner-shareable forms | `c8,c3,0`-`3` | QEMU's own | yes, `Translations` |
| TLBI, local forms | `c8,c5`-`c7` | QEMU's own | no |
| Branch predictor, data cache | | nothing (as now) | no |

ICIMVAU's line is translated to a physical address with the guest's own tables at the moment it runs; if that fails, everything is dropped. Dropping more than asked is always allowed by the architecture.

- [ ] **Step 1: Write the failing tests** in `tests/tests_arm.cpp`. Each runs a two-instruction routine at A, replaces it, and runs it again:
  - `arm_code_dropped_on_invalidate`: the replacement is written by the host, so Unicorn does not see it. Without an invalidate the old code runs (this pins that the test can tell); after ICIALLU, ICIALLUIS, and ICIMVAU of that line, the new code runs. ICIMVAU of another page leaves the old code running.
  - `arm_code_dropped_through_alias`: RAM mapped at 0 and `0x1F000000`; code run at 0, rewritten by the core at `0x1F000000`, ICIMVAU of the `0x1F000000` address: the new code runs at 0.
  - `arm_code_dropped_in_own_block`: the invalidate and the call to the rewritten routine are in one straight run of code, `run(100)`: right result, exact cycle count.
  - `arm_shared_maintenance_reported`: each row of the table: the callback's count and content.
  - `arm_fresh_mode`: with `set_fresh(true)` the host's replacement runs with no invalidate at the next `run`, and a page-table entry changed by the host takes effect with no TLBI.
- [ ] **Step 2: Run them; expect FAIL.**
- [ ] **Step 3: Write the patch and the wrapper.** The three code operations get write functions that report through the trace callback (new kinds, the line's physical address as the argument); so do the shared TLB ones, after QEMU's own work. New `uc_vita_drop(uc_engine*, int what, int64_t line)`. A flush never happens while translated code is running: `ArmCore` notes it, ends the inner run as it does for `recheck`, applies it, and goes on with the same `run`.
- [ ] **Step 4: Run all `arm_*` tests; expect PASS.**
- [ ] **Step 5: Documents.** STANDINS 63 is rewritten: a core runs new code only after the guest invalidates, as on hardware, but an invalidate drops more than the line asked for (a whole translated block).
- [ ] **Step 6: Commit** (`ArmCore: cache and TLB maintenance drops translations`).

### Task 4: Diagnostics with five processors

**Files:**
- Modify: `src/core/diagnostics.{h,cpp}`, `tests/tests_m3.cpp`

**Interfaces:**
- Produces: `MmioRecord` gains `std::uint8_t processor = 0`. `Diagnostics::format(const MmioRecord&)` stays static; a member `std::string describe(const MmioRecord&) const` puts the processor's name in front. Traces and stop reports use `describe`.
- A stop called without a pc (`stop(kind, detail)`) names the processor for the Cmep too: `VitaMachine` calls `name_processor(0, "cmep")`. `CmepMachine` on its own names nobody, so its messages do not change.
- `static constexpr unsigned kPatience = 4`: a wait that other busy processors excuse is stopped all the same after `kPatience` stuck windows of the waiting processor's instructions. Its detail ends with `; <name> was busy all along`.

- [ ] **Step 1: Write the failing tests** in `tests/tests_m3.cpp`:
  - `diag_accesses_name_processor`: accesses from processors 0, 1 and 3 in one report; `describe` starts with `cmep: `, `core 0: `, `core 2: `; with no names set it equals `format`.
  - `diag_stuck_wait_bounded`: processor 1 polls one address, processor 2 only computes, window 1000: no stop at 3999 instructions of processor 1, a stop by 4256 whose detail names core 0, the address and core 1. If processor 1 does something else in between, the count starts again.
- [ ] **Step 2: Run; expect FAIL. Step 3: Implement**, with `static_assert(kChannels == static_cast<int>(Channel::Arm) + 1)`. **Step 4: Run all `diag_*` and `stuck_wait_*` tests; expect PASS.**
- [ ] **Step 5: Commit** (`Diagnostics: accesses name their processor; no wait is excused for ever`).

### Task 5: `VitaMachine` runs four cores

**Files:**
- Modify: `src/machine/vita_machine.{h,cpp}`, `src/machine/cmep_machine.h` (`MachineOptions`), `src/machine/run_command.cpp`, `tests/tests_machine.cpp`, `docs/STANDINS.md`

**Interfaces:**
- Consumes: Tasks 1-4.
- Produces: `MachineOptions::arm_fresh` (`bool`, false), handed to every core. `arm_slice` now means "instructions a core runs that is the only ARM core awake". `VitaMachine::where() const`: one line, `core 0 asleep at 40036d7c, core 1 ...`, for messages. `kProcessors = 5`; `static_assert(kProcessors == Diagnostics::kProcessors)`.

Rules this task fixes:
- A release resets all four cores and starts them at the same time; a hold stops all four. (STANDINS 59 changes: still one register for all, no per-core release known.)
- The processor with the least time goes next; ties go to the lowest number, the Cmep first.
- An ARM core's slice is 1 while two or more ARM cores are out of reset and awake, else `arm_slice`. The Cmep does not count.
- `sev` ends the slice. Every other core gets `signal_event()`; a core that was asleep in `wfe` is awake from `max(its own time, the time of the sev)`.
- Shared maintenance goes to the three other cores at once (they are not running).
- With every processor asleep, a clock event that wakes nobody costs one instruction of `max_instructions`, so a repeating event cannot keep `run` from returning.

Existing synthetic ARM programs were written for core 0 alone. Give `tests_machine.cpp` one helper, `park_other_cores()`: words for `mrc p15,0,r12,c0,c0,5; ands r12,r12,#3; wfine; bne <the wfi>`, put before each such program. Adjust expected counts by that prologue and nothing else.

- [ ] **Step 1: Write the failing tests** in `tests/tests_machine.cpp`:
  - `vita_machine_four_cores_start`: after a release each core stores its MPIDR at `0x40001000 + 4n`; the four words are `0x80000000`-`0x80000003`; no core ran before the release; a hold stops all four.
  - `vita_machine_sev_wakes`: cores 1-3 `wfe` then store; core 0 computes 500 instructions, then `sev`: none stored before, all after, at a time not before the `sev`. With the `sev` first and the `wfe` 500 instructions later: nobody sleeps for good.
  - `vita_machine_barrier`: a barrier written for this test (count down with `ldrex`/`strex`; the last one resets the count to four and signals; the others `wfe` until they see four), 200 times in a row with 8 instructions between, each core adding to its own counter. All four counters are 200 at `arm_slice` 1, 16, 256, 4096, with equal `digest()`. A spinlock around a shared counter gives 800.
  - `vita_machine_deadlock_reported` (Review Focus 2): four cores in `wfe`: `End::Asleep`, `where()` names all four with their pcs.
  - `vita_machine_code_rewritten` (Review Focus 4): core 1 runs a routine, core 0 replaces it (once at the same address, once through the scratch alias), ICIALLUIS or ICIMVAU, signals; core 1 runs the new one. A variant without the invalidate gives different results with and without `arm_fresh`.
  - `vita_machine_tlb_broadcast`: MMU on in two cores sharing tables; core 0 changes an entry core 1 has used, then TLBIMVAAIS, signals; core 1 reads through the new mapping. With the local TLBIMVA instead, core 1 still reads the old one.
  - `vita_machine_repeating_event_ends`: everything asleep and an event that reschedules itself: `run(1000)` returns `Budget`.
- [ ] **Step 2: Run them; expect FAIL.**
- [ ] **Step 3: Implement**, then `run_command.cpp`: the "every processor is asleep" message ends with `where()`.
- [ ] **Step 4: Run the new tests and every `vita_machine_*`, `machine_*`, `run_command_*` test; expect PASS.**
- [ ] **Step 5: STANDINS.** Rewrite 59 and 61 (turns, and why cores in step). New: an exclusive store succeeds if the word still has the value that was loaded, so a value changed and changed back in between is not noticed; events and maintenance reach the other cores at once.
- [ ] **Step 6: Commit** (`VitaMachine: four cores in step`).

### Task 6: The devices from 0x83 to 0x88

**Files:**
- Create: `src/hw/register_list.{h,cpp}`, `docs/hardware/interconnect.md`
- Modify: `src/hw/soc/pervasive.cpp`, `src/hw/soc/ddrc.{h,cpp}`, `src/hw/arm/pl310.{h,cpp}`, `src/machine/cmep_machine.h` (`ddrc_ptr()`, `MachineOptions::dram2_bytes = 0x1000000`), `src/machine/vita_machine.{h,cpp}`, `CMakeLists.txt`, `tests/tests_hw.cpp`, `tests/tests_machine.cpp`, `docs/hardware/{pervasive,ddrc,arm-mpcore}.md`, `docs/STANDINS.md`

**Interfaces:**
- Produces:

```cpp
// A device that is only a list of 32-bit registers. ReadWrite gives back what was
// written (0 at first); WriteOnly keeps it for peek, and reading it stops the run:
// nobody has seen what it reads as.
class RegisterList : public Device {
public:
    enum class Kind { ReadWrite, WriteOnly };
    RegisterList(const char* name, std::map<Addr, Kind> registers);
    std::uint32_t peek(Addr offset) const;
};
// Ddrc: a name for the second one
explicit Ddrc(std::uint8_t vendor = 0x01, std::uint8_t type_density = 0x10, const char* name = "ddrc");
```

ARM bus additions:

| Base, size | Device | Registers |
|---|---|---|
| `0xE6000000`, `0x10000` | the Cmep's `Ddrc` | as it is |
| `0xE5880000`, `0x10000` | second `Ddrc`, `"ddrc 1"` | `+0x80A8` joins the storage list; the command registers `+0x8000 + 8n` also take 32-bit writes |
| `0x80000000`, `dram2_bytes` | RAM, a second bank | |
| `0xE8000000`, `0x1000` | `sonyregbus` | `+0x10` W |
| `0xE8301000`, `0x1000` | `grab` | `+0x210` W |
| `0xE20B6000`, `0x1000` | `long timer 5` | `+0x00 +0x04 +0x08 +0x0C +0x1C` W |
| `0xEC070000 + n * 0x100000`, n = 0-5, `0x1000` | `interconnect n` | `+0x78 +0x7C` W |
| `0xEC560000`, `0x1000` | `lpddr1 firewall` | `+0x880 +0x884 +0x888 +0x88C` W |
| `0xEC060000`, `0x1000` | `lpddr0 firewall` | `+0x480 +0x484` W, `+0x488 +0x48C` RW |

Pervasive:
- Read 0, a write stops: `+0x2F0 +0x300 +0x304 +0x308 +0x3124 +0x31A4`.
- Storage: `+0x3C +0x40 +0x48 +0xB0 +0xB4 +0x2F8`; `+0x3010 +0x3094 +0x30C0 +0x30C4`; `+0x10FC0`; and at both `+0x1000` and `+0x2000` plus `0x24 0x28 0x40 0x48 0x154 0x158 0x164 0x170 0x174`.
- `+0x5C`, `+0x60`: writing 1 finishes at once: the register reads 0, and `+0xC0` bit 3 (for `0x5C`) or bit 4 (for `0x60`) is set. Any other value stops the run.
- `+0xC0`: reads those two bits; writing a one clears that bit.

PL310: `+0x000` reads `0x410000C7`; storage `+0x100 +0x104 +0x108 +0x10C +0xF60 +0xF80`; the operations `+0x730 +0x770 +0x77C` take any write, do nothing (there is no cache) and read 0, finished.

- [ ] **Step 1: Write the failing tests**: `register_list_kinds` (both kinds, an unlisted offset, a size other than 4, `reset`), `pervasive_bus_operations` (the two operations and `+0xC0`, in SKBL's order), `pervasive_skbl_registers` (each list above), `pl310_registers` (replaces `pl310_control_only`), `ddrc_second_controller` (32-bit commands 1 and 5 on two channels: status `0x11`, then `0x44`), and in `tests_machine.cpp` `vita_machine_soc_map`: from ARM code, one access to every row of the bus table; a read of `long timer 5` `+0x00` stops naming the device; the Cmep's bus still answers none of the new addresses.
- [ ] **Step 2: Run; expect FAIL. Step 3: Implement. Step 4: Run them and the existing `pervasive_*`, `ddrc_*`, `vita_machine_*` tests; expect PASS.**
- [ ] **Step 5: Documents.** Hardware pages, with each value's source (trace or psp2). STANDINS: row 56 changes; new rows for the pervasive words that read 0 (among them reset `+0x1154`, whose 0 makes SKBL program the debug-bus firewall; a retail console may read 1), the two operations that finish at once, the second DDR controller's identity, the second bank's size (16 MiB: beyond it the run stops), and the write-only registers. One pervasive object serves both sides, and neither side is refused what the other uses: say so in `pervasive.md`.
- [ ] **Step 6: Commit** (`The devices SKBL sets up between 0x83 and 0x88`).

### Task 7: The tool

**Files:**
- Modify: `src/machine/run_command.{h,cpp}`, `tools/vitaemu/main.cpp`, `tests/tests_machine.cpp`, `CMakeLists.txt`, `README.md`

**Interfaces:**
- Produces: `RunRequest::arm_fresh` (`bool`), refused with `arm_script`; `vitaemu run --arm-fresh`, an option without a value.
- `kLastKnownProgress` stays `0x83` here; Task 8 raises it. A run counts as having reached it when **`arm0`** showed it: other cores show the same codes earlier.

- [ ] **Step 1: Write the failing tests**: `run_command_arm_fresh` (a synthetic program that rewrites code without an invalidate gives different progress codes with and without it; refused with `arm_script`), and `vitaemu_rejects_unknown_options`, a CTest entry that runs the built `vitaemu` with `--arm-frseh`, with `--untill 0x83`, and with `--max-instructions -1`: exit status 2 each, the message names the option.
- [ ] **Step 2: Run; expect FAIL. Step 3: Implement**: a list of known options, checked before anything is opened; usage text and README for `--arm-fresh` and the new meaning of `--arm-slice`. **Step 4: Run the `run_command_*` tests; expect PASS.**
- [ ] **Step 5: Commit** (`vitaemu: --arm-fresh; unknown options are refused`).

### Task 8: 0x88 on the real firmware

**Files:**
- Modify: `tests/tests_skbl.cpp`, `src/machine/run_command.h` (`kLastKnownProgress = 0x88`), `CMakeLists.txt`, `docs/boot/kernel-boot-loader.md`, `README.md`, `docs/superpowers/specs/2026-12-22-milestone-4-arm-design.md` (measured numbers), `docs/STANDINS.md`

**Prediction, before the first run.** Core 0 shows 0x81-0x88, cores 1-3 show 0x85-0x88. Core 0 is at instruction 110566 (default console) and 106146 (`--dip 32`) at 0x83, as in stage 1, and near 404000 and 395500 at 0x88. The run then stops at core 0's write to `0x1A000100`, the interrupt controller. Any other stop is a finding: write it into `kernel-boot-loader.md` before changing code.

- [ ] **Step 1: Write the tests** in `tests/tests_skbl.cpp`; `stopped_beyond_83` becomes `stopped_beyond_88` (bus fault, `core 0: write of 4 bytes at 1a000100`):
  - `skbl_reaches_88`: default console: the codes above per core and in order for each, every core's 0x88 before the stop, all four cores secure with MMU, both level 1 caches on (SCTLR bits 0, 2, 12) and PL310 `+0x100` bit 0 set; the banner's pins unchanged.
  - `skbl_silent_88`: the same on `--dip 32`, no serial text, and no access to `0xE5880000`.
  - `skbl_repeatable` (existing, extended): two runs, equal `digest()`.
  - `skbl_slice_1`, `skbl_slice_16`, `skbl_slice_4096`, `skbl_fresh`: each one run whose digest equals a default run's. Separate tests so that they run side by side.
  - `run_command_real_to_88` (was `..._to_83`): `--until 0x88` and without it: exit status 0 both.
  Existing 0x83 tests keep their checks up to 0x83.
- [ ] **Step 2: Run `skbl_reaches_88` and `skbl_silent_88` with the firmware variables; compare with the prediction.** Then the others, in parallel.
- [ ] **Step 3: Measure** the time of a Release run to 0x88 at slices 1 and 256 and with `--arm-fresh`; put the numbers in the design's risk 6. If `skbl_fresh` takes over five minutes in Debug, give it its own timeout and say so in the test.
- [ ] **Step 4: Raise `kLastKnownProgress`, run the whole suite with and without the firmware variables; expect all green** (skips without them).
- [ ] **Step 5: Documents.** `kernel-boot-loader.md`: a "0x83 to 0x88 (seen)" section with the access table, the differences from psp2 (`0xE6000094` holds `0x00EC0004` where psp2 says `0x00EC0604`), and what stage 3 starts from. README's status. Run a search of the diff for serial text and key bytes.
- [ ] **Step 6: Commit** (`SKBL reaches 0x88 on four cores`).

Then a review of the whole branch, done in the same session with no reviewer agent (user decision), and superpowers:finishing-a-development-branch.

## Not in this stage

- The interrupt controller, the Cmep's reset register, the mailbox from the ARM side, a running long timer: stage 3.
- From the carry list, left for later because nothing here depends on them: the wording and order of `--until` and "second_loader reported success" messages, stale `running` flags after `run`, `apply.cmake` and untracked files, `reset()` leaving no core when Unicorn cannot open, untested `c7,c8,2`-`7`.
