# Milestone 4 stage 1: ARM core 0 runs SKBL to 0x83 — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `vitaemu run` goes on from second_loader into ARM core 0, which runs Sony's unmodified 3.65 secure kernel boot loader (SKBL) from the reset vector to progress code 0x83.

**Architecture:** Unicorn (QEMU 5.0.1's translator) is fetched at a pinned commit, patched into a system emulator, and wrapped by `ArmCore`, the only code that sees it. A new `VitaMachine` owns the existing `CmepMachine`, an ARM `Bus` that maps the same RAM and device objects, the cores and the `Scheduler`, and always runs the processor furthest behind.

**Tech Stack:** C++20, MSVC (Visual Studio 2022's bundled CMake, `-G "Visual Studio 17 2022" -A x64`), Unicorn at commit `7c5db94` (GPL-2.0), the existing `Bus`/`Device`/`Diagnostics`/`Scheduler`.

**Spec:** `docs/superpowers/specs/2026-12-22-milestone-4-arm-design.md` (stage 1 row; sections "Unicorn in the build", "Patches to Unicorn", "`ArmCore`", "Machine", "Time and interleaving", "Reset and release", "Tool", "The serial banner"). Evidence for what SKBL does: `.superpowers/research/m4-kbl-inventory.md` (sections 1, 2 "Entry to 0x83", table "Before 0x83", 5); source it cites: `.superpowers/refs/psp2`. Spike to start from: `.superpowers/spike-unicorn/` (`unicorn-spike.patch`, `spike.c`, `FINDINGS.md`).

## Global Constraints

- No key, seed, IV or modulus bytes, Sony code or firmware in the repository, documents, logs, tests, commit messages or chat. Real-firmware tests read `VITAEMU_KEYS` and `VITAEMU_FW_365` and exit 77 without them.
- No guest patching beyond STANDINS 6. An access to an unmodelled address or register offset stops the run with the guest pc; nothing reads as zero because nobody modelled it.
- Every assumption about hardware gets a row in `docs/STANDINS.md`.
- Only `src/cpu/arm/` includes `<unicorn/unicorn.h>`. Nothing outside the patch files uses Unicorn's private headers.
- Devices model only the offsets the inventory lists for "Before 0x83"; each has a page under `docs/hardware/` and unit tests.
- Same inputs and settings give the same run, instruction for instruction. No host time enters.
- psp2 is an AI-assisted reconstruction: where the firmware disagrees with it, the firmware wins and the difference is written into `docs/boot/kernel-boot-loader.md`.
- Every build and test call runs under a hard timeout; no program may open a dialog. Build: `"C:/Program Files/Microsoft Visual Studio/2022/Community/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe" --build build --config Debug --target vitaemu_tests`. One test: `build/Debug/vitaemu_tests.exe <name>` (exit 0 pass, 77 skipped). New tests are added to the `foreach` list in `CMakeLists.txt` and to a `register_arm_tests` function called from `tests/tests.cpp`.
- Licence: the project's own source is GPL-2.0-only (user decision, 2026-12-22).
- Commits: the project rule is no commit unless the user asks. The commit step at the end of each task is done only if the user has said so for this stage; otherwise leave the tree as is and say so.
- ARM test programs are hand-assembled 32-bit words (or 16-bit Thumb halves) written in the test with one comment per instruction; no assembler is added to the build.

## Review Focus

1. The ARM runs into an address nothing maps, or a device offset nobody modelled (the normal way this stage ends after 0x83): the run stops with the core number, the pc and the address, exit status per Task 5; no host crash, no Unicorn error code shown raw. Pinned by `arm_unmapped_stops` (Task 1) and `vita_machine_unmodelled_register_stops` (Task 4).
2. The guest takes an exception with no usable vector (undefined instruction at reset with zeroed memory, or a prefetch abort loop at the vectors): the run ends by the instruction limit or a diagnostic stop naming the exception, not a hang. Pinned by `arm_exception_storm_ends` (Task 2).
3. A console whose scratch buffer holds no SKBL (stage 0 only, synthetic loaders, a failed second_loader): the ARM is never released and no ARM instruction runs; a released ARM with no code at 0 stops as in 1. Pinned by `vita_machine_arm_held_until_release` (Task 4).
4. A guest that polls a UART or pervasive status bit that never changes: a stuck-wait stop naming the device and the core, as on the Cmep side. Pinned by `vita_machine_arm_stuck_wait` (Task 4).
5. `vitaemu run --until` given a code that never appears, a value that is not a byte, or together with `--arm-script`: exit 1 (or a usage error) with the reason. Pinned by `run_command_until` (Task 5).

---

### Task 1: Unicorn in the build, the licence, and a counted `ArmCore`

**Files:**
- Create: `third_party/unicorn/0001-system-mode.patch`, `third_party/unicorn/apply.cmake`, `third_party/unicorn/README.md`, `LICENSE` (GPL-2.0 text), `src/cpu/arm/arm_core.h`, `src/cpu/arm/arm_core.cpp`, `tests/tests_arm.cpp`
- Modify: `CMakeLists.txt`, `THIRD_PARTY_NOTICES.md`, `README.md` (licence line), `tests/tests.cpp`

**Interfaces:**
- Produces (namespace `vitaemu`, `src/cpu/arm/arm_core.h`):

```cpp
enum class ArmLine { Irq, Fiq };
class ArmCore : public Cpu {
public:
    ArmCore(unsigned index, Bus& bus, Diagnostics& diag);   // Cortex-A9; index 0-3 is the core number
    // Gives the core direct access to RAM the bus also maps at `base`. Call for every
    // RAM mapping of the ARM bus before the first run. Everything not mapped this way
    // goes to the bus.
    void map_ram(Addr base, std::uint8_t* host, std::size_t size);
    RunResult run(std::uint64_t max_instructions) override;   // cycles = instructions executed
    void set_irq(unsigned line, bool level) override;         // 0 = IRQ, 1 = FIQ
    void reset() override;                                    // secure SVC, ARM state, pc 0
    std::uint32_t pc() const override;
    std::uint32_t reg(unsigned n) const;                      // r0-r15
    void set_reg(unsigned n, std::uint32_t value);
    std::uint32_t cpsr() const;
    std::uint64_t instructions() const;                       // since construction
    unsigned index() const;
};
```

- Patch API added to Unicorn in this task (declared in `include/unicorn/unicorn.h` by the patch): `uc_err uc_vita_system(uc_engine*)` and `uc_err uc_vita_set_line(uc_engine*, int line, int level)`: the spike's two functions, renamed, with the word "spike" gone.

- [ ] **Step 1: Bring Unicorn in.** In `CMakeLists.txt`: `FetchContent_Declare(unicorn GIT_REPOSITORY https://github.com/unicorn-engine/unicorn.git GIT_TAG 7c5db94 PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/third_party/unicorn/apply.cmake)` with `UNICORN_ARCH=arm`, `UNICORN_BUILD_TESTS=OFF`, `BUILD_SHARED_LIBS=OFF` set before it (also `UNICORN_INSTALL=OFF`, `UNICORN_LEGACY_STATIC_ARCHIVE=OFF`; the spike built this way with 0 errors). `apply.cmake` resets the checkout to the pinned commit, then applies every `*.patch` beside it in name order with `git apply`, so running it twice is harmless. `0001-system-mode.patch` is the spike's patch with the renames above. Unicorn's own targets are compiled without `/W4`. New library `vitaemu_arm` (`src/cpu/arm/arm_core.cpp`), linking `unicorn` privately and `vitaemu_core` publicly; `vitaemu_tests` links it.

Verify: configure and build finish with 0 errors; `git -C build/_deps/unicorn-src diff --stat` shows only the patched files.

- [ ] **Step 2: Write the failing tests** in `tests/tests_arm.cpp` (each builds a `Bus` with one `Ram`, an `ArmCore`, and a few instruction words):
  - `arm_runs_counted`: a loop of `add r0, r0, #1` / `b .-4`; `run(1000)` returns `{1000, Budget}` and `r0 == 500`; `run(1)` then returns `{1, Budget}` and the count is 1001; `instructions() == 1001`.
  - `arm_shares_ram`: the program stores `0x12345678` at an address; the bytes are in the `Ram` the bus maps; a host write to another word is what the program then loads.
  - `arm_bus_device_access`: a test `Device` at `0xE0000000`: a 4-byte store reaches `write(0x10, 4, v)`, a 1-byte load reaches `read(0x21, 1)`; the bus observer saw the core's pc for each.
  - `arm_unmapped_stops`: a load from an address nothing maps: `run` returns `Fault`, `diag.stopped()`, the report's pc is the faulting instruction's address and its text names the address and "core 0". Same for a device that throws `UnmappedOffset`, and for execution reaching unmapped memory.
- [ ] **Step 3: Run them; expect a build failure (no `ArmCore`).**
- [ ] **Step 4: Implement `ArmCore`.** One `uc_engine` per core (`UC_ARCH_ARM`, `UC_MODE_ARM`, CPU model Cortex-A9), `uc_vita_system` called at construction. RAM through `uc_mem_map_ptr`; every other address through Unicorn's unmapped-access and MMIO hooks into `Bus::read`/`write` with `bus.set_pc` and `diag.set_pc` first; a bus fault calls `diag.stop("bus fault", ...)` and `uc_emu_stop`. `run` uses `uc_emu_start` with the instruction count; `diag.note_instructions` is told how many ran.
- [ ] **Step 5: Run the four tests; expect PASS. Run the whole suite without firmware inputs; expect the same pass count as before plus four.**
- [ ] **Step 6: Licence.** `LICENSE` holds the GPL-2.0 text; `README.md` says the project is GPL-2.0-only and why (Unicorn); `THIRD_PARTY_NOTICES.md` gains Unicorn (GPL-2.0, commit, that it is patched, where the patches are); `third_party/unicorn/README.md` lists each patch and what it changes.
- [ ] **Step 7: Commit** (`Milestone 4 stage 1: Unicorn in the build, ArmCore runs counted`).

### Task 2: System mode: exceptions, TrustZone, lines, sleep, and the CPU features SKBL uses

**Files:**
- Create: `third_party/unicorn/0002-halt-and-sysregs.patch`, `docs/hardware/cortex-a9.md`
- Modify: `src/cpu/arm/arm_core.{h,cpp}`, `tests/tests_arm.cpp`, `docs/STANDINS.md`

**Interfaces:**
- Consumes: Task 1's `ArmCore`.
- Produces, added to `ArmCore`:

```cpp
bool halted() const;                         // waiting in wfi or wfe
bool secure() const;                         // SCR.NS clear, or Monitor mode
// A system register by coprocessor coordinates; `secure_bank` picks the banked copy.
std::uint32_t sysreg(unsigned cp, unsigned opc1, unsigned crn, unsigned crm, unsigned opc2, bool secure_bank) const;
std::function<void(const std::string& what)> on_trace;   // exception taken, world switch, sleep, wake
```

- `run` returns `Sleep` when the core executes `wfi` (or `wfe` with no event pending) and nothing is pending; a raised line makes the next `run` take the interrupt.
- Patch API: `int uc_vita_halted(uc_engine*)`. (`wfe`/`sev` across cores and the cache-maintenance hook are stage 2.)

- [ ] **Step 1: Write the failing tests** (the spike's checks, moved into the suite, plus the features the spike did not cover):
  - `arm_reset_state`: after `reset()`: pc 0, CPSR mode SVC with I and F set, ARM state, `secure()`, SCTLR 0 in the secure bank.
  - `arm_exceptions_to_guest`: an undefined instruction enters the vector at `VBAR + 4` in UND mode with the right LR; `svc` enters `+8`; a data abort on a bus fault is **not** delivered (that is a stop, Task 1).
  - `arm_trustzone`: `smc` from secure SVC enters Monitor at `MVBAR + 8`; the monitor sets SCR.NS and returns; `secure()` is false; a read of SCR is then undefined; TTBR0 written in each world reads back per world (`sysreg(..., true/false)`).
  - `arm_lines_and_sleep`: IRQ raised with I clear is taken at the next instruction and again while held (level); lowered, it is not; FIQ likewise with F; with SCR.FIQ set, FIQ enters Monitor; `wfi` gives `Sleep` and `halted()`, a line wakes it, and the instruction counts before and after are exact.
  - `arm_thumb2_vfp_neon`: a Thumb-2 routine reached by `blx` (IT block, `movw`/`movt`, `ldrd`/`strd`, `cbz`) returns the expected value; after CPACR = `0xF00000` and FPEXC.EN, `vmsr fpscr`, a `vadd.f64` and a NEON `vdup`/`vorr` give the expected register bytes; before CPACR is set the same instruction is undefined.
  - `arm_mmu_short_descriptors`: a section mapping and a small-page mapping with TTBCR.N = 2 (TTBR0 and TTBR1 split), AFE = 1, DACR client: a load through each virtual address returns the physical word; an unmapped virtual address gives a data abort to the guest with DFSR and DFAR set; ATS1CPR then PAR gives the physical address.
  - `arm_ldrex_strex`: `ldrex`/`strex` succeeds; with `clrex` between, `strex` reports failure.
  - `arm_impdef_registers`: each of these can be written and read back from secure SVC without an exception, and the write is visible through `sysreg`: ACTLR (`0x149`), the diagnostic register (`c15, 0, c0, 1`), Power Control (`c15, 0, c0, 0`), PLEUAR (`c11, 0, c1, 0`), CP14 TEECR, TEEHBR and JOSCR, PMCR, NSACR (`0x10C00`), CSSELR/CCSIDR (4 ways, 256 sets for the L1 data cache), MIDR reads the profile value.
  - `arm_cache_ops_accepted`: ICIALLU, BPIALL, TLBIALL, DCISW over 4 ways × 256 sets, DCCSW, DCCISW run without an exception.
  - `arm_exception_storm_ends` (Review Focus 2): memory all zero with the vectors pointing at an undefined instruction: `run(100000)` returns `Budget` (not a hang, not a host error); memory unmapped at the vectors: `Fault` with a report naming the address.
- [ ] **Step 2: Run them; expect FAIL** (missing members first; then, once the members exist, record which fail on Unicorn as patched so far in the task notes: that list is the finding of this step).
- [ ] **Step 3: Make them pass.** Order: `halted`/`Sleep`, `secure`, `sysreg`, `on_trace`; then, for each failing CPU check, find the cause in Unicorn's `qemu/target/arm/` and fix it in `0002-halt-and-sysregs.patch` (a register the model lacks is added as storage; a feature forced off for user-mode use is turned back on behind the system-mode flag). MIDR: keep the model's Cortex-A9 value unless SKBL's diagnostic-register path needs another; whichever is used is a STANDINS row ("ARM core ID values") with the cache ID.

If a check cannot be made to pass with a patch of reasonable size (rule of thumb: over 200 lines for one feature), stop the task and report: that is risk 1 of the design.

- [ ] **Step 4: Run the Task 1 and Task 2 tests, then the whole suite; expect PASS.**
- [ ] **Step 5: Write `docs/hardware/cortex-a9.md`:** the model, ID values, each implementation-defined register and how it is modelled (storage, or what it does), what `Sleep` means, what is not modelled yet (private timers, `wfe`/`sev` across cores, cache-maintenance effects).
- [ ] **Step 6: Commit** (`ArmCore: system mode, TrustZone, lines, MMU and the registers SKBL writes`).

### Task 3: The devices SKBL touches before 0x83

**Files:**
- Create: `src/hw/arm/scu.{h,cpp}`, `src/hw/arm/pl310.{h,cpp}`, `docs/hardware/arm-mpcore.md`
- Modify: `src/hw/soc/gpio.{h,cpp}`, `src/hw/soc/uart.{h,cpp}`, `src/hw/soc/pervasive.{h,cpp}`, `tests/tests_hw.cpp`, `CMakeLists.txt`, `docs/hardware/cmep-io.md`, `docs/hardware/pervasive.md`, `docs/STANDINS.md`

**Interfaces:**
- Produces: `class Scu : public Device` (name `"scu"`, mapped at `0x1A000000`, size `0x100`); `class Pl310 : public Device` (name `"pl310"`, at `0x1A002000`, size `0x1000`). Both constructible with no arguments.
- Existing classes keep their constructors.

Source for every offset and required read-back: the inventory's table "Before 0x83". Before coding, open each cited psp2 file and confirm the offsets; a difference goes in the task notes.

- [ ] **Step 1: Write the failing tests** in `tests/tests_hw.cpp`:
  - `scu_registers`: `+0x00`, `+0x0C`, `+0x30`, `+0x50`, `+0x54` store and read back; any other offset throws `UnmappedOffset`.
  - `pl310_control_only`: `+0x100` accepts 0 and reads back 0; any other offset throws (the rest of the PL310 is stage 2).
  - `gpio_arm_side`: port 0 `+0x00` read-modify-write of `0xFF0000`, `+0x10` accepts `0xFF0000` and reads it back; a progress code written the ARM's way (clear `+0x0C`, then set `+0x08`, bits 16-23) produces one `progress` event with the code; the existing `gpio_pins` cases still hold.
  - `uart_idle_status`: status `+0x28` reads `0x300` when nothing is in flight (ready `0x100` and idle `0x200`); a byte written to `+0x70` appears in `text()`; the set-up offsets the inventory lists (`+0x04`, `+0x10`, `+0x20`, `+0x30`, `+0x40`, `+0x50`, `+0x60`, `+0x64`) store; others throw.
  - `pervasive_arm_side`: misc `+0x04` reads the profile value (0: L2 not defective); gate `+0x2100` and UART reset/gate `+0x1120+4n`/`+0x2120+4n` read back; UART clock generator `+0x5000+4n` accepts `0x1001A`; an unlisted offset still stops.
- [ ] **Step 2: Run them; expect FAIL.**
- [ ] **Step 3: Implement.** `Scu` and the PL310 control word are storage. In `Uart::read`, `+0x28` gains bit `0x200`. In `Pervasive`, the new offsets join the storage list; `+0x0004` is read-only from a new constructor default. Check with `second_loader_reaches_success` in mind: the UART status change must not alter what the Cmep side sees except the added bit.
- [ ] **Step 4: Run the new tests and the existing hardware tests (`gpio_pins uart_text pervasive_readback pervasive_live cmep_io_words`); expect PASS.**
- [ ] **Step 5: Documents.** `docs/hardware/arm-mpcore.md` (SCU and PL310 as far as modelled); the GPIO, UART and pervasive pages gain the new offsets; STANDINS rows: "pervasive `+0x04` reads 0", "UART is always idle".
- [ ] **Step 6: Commit** (`Devices for the ARM side up to 0x83: SCU, PL310 control, GPIO, UART, pervasive`).

### Task 4: `VitaMachine`: both processors on one clock

**Files:**
- Create: `src/machine/vita_machine.{h,cpp}`
- Modify: `src/machine/cmep_machine.{h,cpp}` (accessors only), `CMakeLists.txt` (`vitaemu_machine` links `vitaemu_arm`), `tests/tests_machine.cpp`, `docs/STANDINS.md`

**Interfaces:**
- Consumes: `ArmCore` (Tasks 1-2), `Scu`, `Pl310` (Task 3), `CmepMachine`.
- Produces, in `CmepMachine`: `std::shared_ptr<Ram> secure_ram0() const`, `std::shared_ptr<Ram> dram() const`, and shared-pointer accessors for the devices the ARM bus maps (`gpio_ptr(port)`, `uart_ptr(port)`, `pervasive_ptr()`, each returning the `std::shared_ptr`; the existing reference accessors `gpio(port)`, `uart(port)`, `pervasive()` stay); `MachineOptions` gains `std::uint64_t arm_ps_per_instruction = 1000`, `std::uint64_t arm_slice = 256`, `std::uint64_t cmep_slice = 1000`.
- Produces (`src/machine/vita_machine.h`):

```cpp
namespace armmap {
inline constexpr Addr scratch = 0x00000000, scratch_alias = 0x1F000000;   // secure_ram0, 0x8000 bytes
inline constexpr Addr dram = 0x40000000;
inline constexpr Addr scu = 0x1A000000, pl310 = 0x1A002000;
inline constexpr Addr gpio0 = 0xE20A0000, uart0 = 0xE2030000, pervasive = 0xE3100000;
}
class VitaMachine {
public:
    explicit VitaMachine(const MachineOptions& options = {});
    CmepMachine cmep;                 // everything that existed before, unchanged
    Bus arm_bus;
    Scheduler scheduler;
    ArmCore& core(unsigned n);        // 0-3
    bool arm_released() const;        // the reset register went from the hold value to 0
    enum class End { Budget, Asleep, Stopped, Reached };
    // Runs until: `max_instructions` in total (Cmep + ARM), every processor asleep with
    // nothing able to wake it, a diagnostic stop, or `until` (a progress code) appears.
    End run(std::uint64_t max_instructions, std::optional<unsigned> until = std::nullopt);
    // Per processor: instructions run and the machine clock, at each progress code.
    std::string digest() const;
};
```

- Events: `cmep.events()` stays the one list; each `MachineEvent` gains `std::string source` (`"cmep"`, `"arm0"`...), set by the machine from whichever processor was running.

Rules this task fixes:
- The ARM bus maps `secure_ram0` at both `scratch` and `scratch_alias`, DRAM, the two new devices, and the same GPIO 0, UART and pervasive objects the Cmep bus maps. Nothing else: the mailbox and the Cmep controller word join in stage 3.
- A write of 0 to pervasive `kArmReset` after the hold value `0x0001000F` releases the ARM: core 0 is reset and becomes runnable. Cores 1-3 exist but are never run in this stage (STANDINS row "cores 1-3 held in reset until stage 2", to be removed there). A write of the hold value puts core 0 back in reset.
- Clock: the Cmep's time per instruction comes from its clock rate as now; the ARM's is `arm_ps_per_instruction` (STANDINS row "ARM instruction time"). `run` picks the runnable processor whose own time is smallest (ties: Cmep first), runs it for its slice or less, and advances `scheduler` to the smallest processor time. A processor asleep takes the machine's time.
- One `Diagnostics` (`cmep.diag`) serves both; ARM stops say "core N".

- [ ] **Step 1: Write the failing tests** in `tests/tests_machine.cpp` (synthetic: a hand-assembled MeP program as in `machine_guest_sequence`, and hand-assembled ARM words placed in `secure_ram0`):
  - `vita_machine_memory_map`: a word written through the Cmep bus at `0x1F000010` is read by the ARM at `0x10` and at `0x1F000010`; DRAM likewise at `0x40000000`; the same `Uart` object answers both buses.
  - `vita_machine_arm_held_until_release` (Review Focus 3): with ARM code at 0 and no release, `run` executes Cmep instructions only (`core(0).instructions() == 0`); after the MeP program writes `0x1000F` then `0` to the reset register, core 0 runs from pc 0 in secure SVC; cores 1-3 have run nothing.
  - `vita_machine_progress_from_arm`: the ARM program writes 0x81 then 0x83 to GPO; events carry `source == "arm0"`; `run(N, 0x83)` returns `Reached` and stops within one ARM slice of the write.
  - `vita_machine_interleave_repeatable`: two machines given the same programs produce equal `digest()`; changing `arm_slice` from 256 to 1 changes neither program's result.
  - `vita_machine_clock`: after the Cmep sleeps for good, an ARM loop of 1,000,000 instructions advances `scheduler.now()` by `1,000,000 * arm_ps_per_instruction` (± one slice).
  - `vita_machine_unmodelled_register_stops` (Review Focus 1): the ARM reads `0xE3100300`: `End::Stopped`, report names core 0, the pc and the address.
  - `vita_machine_arm_stuck_wait` (Review Focus 4): the ARM polls a pervasive word for a bit that never sets: a stuck-wait stop naming the register and core 0.
  - `vita_machine_all_asleep`: Cmep asleep with nothing to wake it and the ARM in `wfi` with no line: `End::Asleep`.
- [ ] **Step 2: Run them; expect a build failure, then FAIL.**
- [ ] **Step 3: Implement `VitaMachine` and the accessors.** `ArmCore::map_ram` is called for each RAM mapping with the `Ram`'s bytes. The release rule hangs on the pervasive write (the device already reports it as the event `arm reset`).
- [ ] **Step 4: Run the new tests and every existing `machine_*`, `second_loader_*`, `secure_kernel_*`, `arm_standin_*` test with the firmware inputs set (in the background; they take minutes); expect PASS: `CmepMachine` behaves as before.**
- [ ] **Step 5: STANDINS rows** (address-0 alias of the scratch buffer; all cores released by one write, cores 1-3 held this stage; ARM instruction time).
- [ ] **Step 6: Commit** (`VitaMachine: the Cmep and ARM core 0 on one clock`).

### Task 5: The tool: `vitaemu run` goes on into the ARM; consoles with DIP switches

**Files:**
- Modify: `src/machine/run_command.{h,cpp}`, `tools/vitaemu/main.cpp`, `src/console/console.{h,cpp}`, `tools/vitaemu-fw/main.cpp`, `src/core/diagnostics.{h,cpp}` (channel `Arm`), `tests/tests_machine.cpp`, `tests/tests_m2.cpp` or wherever `console_create` lives, `README.md`

**Interfaces:**
- Consumes: `VitaMachine` (Task 4).
- Produces: `RunRequest` gains `std::optional<unsigned> until` and `std::optional<std::uint64_t> arm_slice`; `inline constexpr unsigned kLastKnownProgress = 0x83;` in `run_command.h`; `Channel::Arm` (`--trace arm`: `ArmCore::on_trace` lines, prefixed `arm0:`); `void Console::set_dip_switch(unsigned n, bool on)` and `bool Console::dip_switch(unsigned n) const` (n 0-255).

Behaviour:
- Without `--arm-script`, `run_second_loader` builds a `VitaMachine` and runs it. Report lines for progress codes and UART text are prefixed with their source (`cmep:`, `arm0:`). The run ends at the first of: a diagnostic stop, the instruction limit, everything asleep, or `--until`.
- Exit status: with `--until <code>`, 0 if that code appeared, else 1. Without it, 0 if `kLastKnownProgress` appeared and second_loader never wrote its failure word, else 1; the report's last line says which ending it was and, on a stop after the last known code, prints the stop as information ("stopped beyond what this build models: ...").
- `--arm-script` keeps today's behaviour exactly (Cmep only, stand-in); it is removed in stage 3. `--until` with `--arm-script` is a usage error. `--until` takes a hex or decimal byte; anything else is a usage error.
- `--arm-slice <n>` (n ≥ 1) overrides `MachineOptions::arm_slice`.
- `vitaemu-fw console new ... --dip <n>` (repeatable) sets DIP switches in the console's scratchpad store. Where the eight DIP words sit in the scratchpad, and which of them second_loader copies into the KBL parameter block at `+0x40`, is read from `.superpowers/refs/psp2/security/second_loader/kbl_param.c` and `docs/boot/kbl-param.md` and written into `docs/boot/kbl-param.md`; word 3 (the ASLR seed) cannot be set (refused with a message).

- [ ] **Step 1: Write the failing tests:**
  - `run_command_synthetic` / `run_command_exit_status` (existing, updated): the synthetic second loader now also leaves a small ARM program at the scratch buffer that writes 0x81, 0x82, 0x83 to GPO and executes `wfi`; exit 0, and the report has `arm0:` progress lines after the `cmep:` ones. A variant whose ARM program stops at 0x82: exit 1, last line names 0x82 as the last code seen.
  - `run_command_until` (Review Focus 5): `until = 0x82` → exit 0 and the run ends before 0x83 is written; `until = 0x99` → exit 1 with "0x99 never appeared"; `until` together with `arm_script` → `std::invalid_argument`; the parser refuses `--until 0x1FF` and `--until banana`.
  - `run_command_arm_trace`: with `Channel::Arm` on, the report shows the core leaving reset and its `wfi`; nothing key-bearing.
  - `console_dip_switches`: `set_dip_switch(197, true)` survives `save`/`load`; `dip_switch(197)` is true and 196 false; setting 96-127 throws; a console made with no `--dip` has every switch off, as before.
- [ ] **Step 2: Run them; expect FAIL.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run them and `run_command_arm_script`; expect PASS. Run the whole suite without firmware inputs.**
- [ ] **Step 5: README:** the `run` and `console new` options; "Status" is updated in Task 6, not here.
- [ ] **Step 6: Commit** (`vitaemu run continues into ARM core 0; --until, --arm-slice, --trace arm; console DIP switches`).

### Task 6: Sony's SKBL to 0x83

**Files:**
- Create: `docs/boot/kernel-boot-loader.md`
- Modify: whatever the run shows is missing (devices of Task 3, `ArmCore`, patches), `tests/tests_secure.cpp` (or a new `tests/tests_skbl.cpp`), `tests/test_firmware.h`, `CMakeLists.txt`, `README.md`, `docs/STANDINS.md`, `docs/boot/second-loader.md`

**Interfaces:**
- Consumes: everything above; `RealFirmware` in `tests/test_firmware.h` (it installs the 3.65 update on a generated console).

- [ ] **Step 1: Write the prediction** at the top of the task notes before running anything, from the inventory and `docs/boot/kbl-param.md`: the order of register accesses from the reset vector to 0x83; which of the consoles below prints a banner. Working expectation to confirm or correct: the default generated console has CP version and board ID zero, so SKBL forces switch 197 on and prints its banner on UART 1; a console with CP version words set non-zero and no debug switch shows 0x82 and 0x83 and sends nothing.
- [ ] **Step 2: Write the failing acceptance tests** (gated on `VITAEMU_KEYS` and `VITAEMU_FW_365`):
  - `skbl_reaches_83`: default console; `VitaMachine` after stage 0, eMMC and syscon attached as in `second_loader_reaches_success`; `run(limit, 0x83)` returns `Reached`. Then: the progress events after second_loader's last code are exactly 0x81, 0x82, 0x83, all from `arm0`; core 0 is in secure SVC; cores 1-3 ran nothing; the ARM's first instruction was fetched from address 0; the UART text since release is non-empty, printable ASCII, and its first line is pinned by length and a SHA-256 of the text (not the text itself).
  - `skbl_silent_console`: a console made so that no debug port is on (per Step 1's finding): 0x83 is reached and no UART character is sent after the ARM's release.
  - `skbl_repeatable`: two runs to 0x83 give equal `digest()`; a run with `arm_slice = 1` reaches 0x83 with the same ARM instruction count for core 0.
  - `run_command_real_to_83`: `run_second_loader` with `until = 0x83` exits 0 and its report holds the `arm0:` lines; with no `until` it exits 0 and its last line reports the stop beyond 0x83.
- [ ] **Step 3: Run `skbl_reaches_83`; expect FAIL at the first thing missing.** Then repeat until it passes: read the stop report; find the access in psp2; decide whether it is a missing register (add it to the device, its page and its unit test), a CPU feature (a test in `tests_arm.cpp` first, then the fix), or a disagreement with psp2 (write it down). Never add an offset the run has not asked for; never make a read return a value "to get past" without the psp2 line or the firmware's own use of it as the reason. Each addition is one line in the task notes: what stopped, where, why the fix is right.
- [ ] **Step 4: Run all four acceptance tests; expect PASS. Run the whole suite with and without the firmware inputs (with them: in the background, about ten minutes); expect every test to pass, none skipped with inputs.**
- [ ] **Step 5: Documents.** `docs/boot/kernel-boot-loader.md`: what the ARM finds at reset, SKBL's steps to 0x83 as the emulator saw them (register by register), where that differed from psp2, the banner rule, and "What runs today"; it also condenses the rest of the inventory (to 0xA9) marked "from psp2, not yet run". `docs/boot/second-loader.md`: second_loader leaves four loads (the vector page at `0x1F000000` among them), not three. README status: "milestone 4 stage 1". STANDINS: every row this stage added is present and numbered.
- [ ] **Step 6: Commit** (`Milestone 4 stage 1: Sony's SKBL runs on ARM core 0 to 0x83`).
