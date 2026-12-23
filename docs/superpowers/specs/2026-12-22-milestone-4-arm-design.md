# Milestone 4: the ARM cores run Sony's kernel boot loaders

Date: 2026-12-22. Status: approved 2026-12-22; built, all four stages.

Parent: `2026-12-21-vitaemu-design.md` (milestone 4 row; open question 6).

## Corrected for stage 2 (2026-12-22)

SKBL was traced from 0x83 to 0x88 with a throwaway four-core program before stage 2
was planned. It showed these parts of the approved design to be wrong or missing; the
sections named below now say what was found.

- **Time and interleaving.** One slice length for everything does not work. Cores that
  are awake together now run one instruction at a time; the slice setting is for a
  core that is awake alone.
- **Non-goals, The serial banner.** The console as generated has no communication
  processor, so SKBL turns its default switches on: it is the default console that
  prints the banner and takes the development-kit branches, and `--dip 32` that does not.
- **Patches to Unicorn, Code rewritten behind a core's back.** Added: each core's own
  number, the fixed bits of SCTLR, two preload-engine registers, and translation-table
  maintenance broadcast to the other cores. A core's own write through the scratch
  buffer's other address is not handled by Unicorn.
- **Devices.** The list now matches the trace.

## Intent

After second_loader releases the ARM, the four Cortex-A9 cores run Sony's own kernel
boot loaders, unmodified: the secure one (SKBL, progress codes 0x81-0x89), then the
non-secure one (NSKBL, 0xA1-0xA9). The host-side ARM stand-in of milestone 3 goes away:
real ARM code resets the Cmep and talks to secure_kernel.

Why this way: the user wants the emulator to reach full speed eventually and chose
QEMU's translator for the ARM cores. This milestone puts that translator behind the
project's own `Cpu` interface and scheduler, so runs stay repeatable while the
firmware is being brought up.

## What the user decided (2026-12-22)

- **One host thread, repeatable.** All ARM cores are interleaved by the scheduler.
  A thread per core is a later milestone, behind a switch that defaults to the
  repeatable mode.
- **A patched copy of Unicorn** supplies the translator (approaches, below).
- Earlier (2026-12-21): own framework; QEMU's translator only for ARM and later MIPS;
  this brings GPL-2.0.

Everything else in this document is the author's call unless marked otherwise.

## Goals

- SKBL runs from the reset vector to 0x89 and enters NSKBL; NSKBL runs to 0xA9. All
  four cores, TrustZone, MMU, L2 cache controller and interrupt controller as the
  loaders program them.
- SKBL performs the Cmep reset and the secure_kernel handshake itself, against the
  real secure_kernel of milestone 3.
- The same inputs give the same run, instruction for instruction, on every core.
- Nothing in the ARM wrapper prevents a later thread-per-core mode: each core's
  translator state is separate, and all device access goes through the bus.

## Non-goals

- Anything after 0xA9: loading `psp2bootconfig.skprx`, the eMMC from the ARM side,
  secure modules, the kernel.
- Speed tuning, threads, save states.
- Branches of the loaders that neither test console takes. The default console takes
  the development-kit branches of SKBL (debug bus, second LPDDR2 controller), so those
  are modelled; the `--dip 32` console takes the release ones.
- An ARM interpreter of our own.

## Anti-goals

- Patching the loaders or secure_kernel. (STANDINS 6 stays the only guest change.)
- A register that reads as zero because nobody modelled it. An access to an unmodelled
  address or offset stops the run with the pc, as on the Cmep side.
- Acceptance that depends on host timing or on a lucky interleaving.

## What the loaders do

From a read of psp2's reconstruction of the boot loaders (it is AI-assisted
reconstruction: every line here is "the source says" until the firmware confirms it).
The full inventory (step sequences, two tables of every register block touched and
what each must read back, file references, and a list of what psp2 does not settle)
is in `Research/m4-kbl-inventory.md`; the source it cites is in
`.superpowers/refs/psp2`, which is outside git. Stage 1 condenses the inventory into
`docs/boot/kernel-boot-loader.md`; the Devices table below is a summary of it and is
unverified until the firmware runs.

- **Entry.** second_loader places SKBL's vector page at `0x1F000000`, which the ARM
  sees at address 0, and three more segments in DRAM. All four cores leave reset in
  secure Supervisor mode, ARM state, MMU off. Cores 1-3 wait once (`wfe`); core 0 goes
  on and wakes them.
- **To 0x83, core 0 only.** GPIO and progress codes, the pervasive revision words, the
  KBL parameter block, DIP switches, then the serial port. The UART is programmed and
  a banner printed **only if a debug DIP switch is set**. On a console with no
  communication processor SKBL sets such switches itself. Without one, 0x82 and 0x83
  appear and no character is sent.
- **0x83 to 0x88, all cores.** Clocks, resets and gates, timers, bus firewalls; then
  page tables, MMU on, the L2 cache controller, caches on. About ten "barriers"
  line the four cores up between steps; every barrier waits for all four.
- **0x88 to 0x89.** The interrupt controller is configured with its security
  extensions and FIQ/IRQ unmasked. TrustZone modules are unpacked into the 2 MiB
  compatibility SRAM and started. One of them resets the Cmep, has first_loader load
  `secure_kernel.enp`, and issues requests `0x80A01` (revocation list), `0x80901`
  (debug area) and `0x1001`. All cores then run a short piece of Thumb code copied
  into the scratch buffer, NSKBL is unpacked, and each core switches to the
  non-secure world for good.
- **0xA1 to 0xA9.** NSKBL repeats the bring-up in the non-secure world: tables, MMU,
  the non-secure view of the interrupt controller, two monitor calls (0x103, 0x101).
  No Cmep traffic, no storage, no syscon.

## Constraints

- Windows first, MSVC, one toolchain. C++20. The existing `Bus`, `Device`,
  `Diagnostics` and `Scheduler`.
- No Sony code, keys or firmware in the repository; real-firmware tests are gated on
  the `VITAEMU_*` variables as before.
- The wiki pages Kernel Boot Loader, SLB2, eMMC/SDIF and pervasive are still not
  available to the author (the wiki blocks automated readers). psp2 is the only
  source for this milestone; where the firmware disagrees with it, the firmware wins
  and the difference is written down.

## Approaches

Measured on 2026-12-22 in two throwaway spikes (`.superpowers/spike-unicorn`,
`.superpowers/spike-qemu`; findings files in each).

1. **A patched copy of Unicorn** (chosen by the user). Unicorn 2.1 is QEMU 5.0.1's
   translator as a library. It builds with MSVC unchanged. As shipped it is not a
   system emulator: it starts the CPU non-secure, hands guest exceptions to the host,
   and has no interrupt lines. A 53-line patch restored QEMU's own exception delivery
   and exposed IRQ and FIQ; with it a Cortex-A9 passed the TrustZone, interrupt, WFI
   and exact-instruction-count checks. About 200 M instructions/s counted, about 5 M/s
   in slices of one instruction. Cost: we maintain patches; each core is its own
   instance with its own translation cache, so code rewritten by another core is not
   seen without extra work (below).
2. **Unicorn as shipped.** Rejected: no interrupts, no secure world.
3. **Upstream QEMU 11** built with MinGW, as a separate program or DLL. Faster (about
   430 M/s counted, over 1000 M/s free-running), current, with multi-core and the A9's
   peripherals built in. Rejected for this milestone: MSVC cannot build it (`cl` fails
   on its GNU C; `clang-cl` is refused and needs a glib port), it is not a library, it
   owns the clock and main loop, and it gave no repeatable two-core run (counted mode
   varied run to run; record/replay refuses more than one CPU).

The `Cpu` interface is the seam: a different translator can replace Unicorn later
without touching devices or the scheduler.

## Design

### Unicorn in the build

- Fetched at configure time at a pinned commit (the spike used `7c5db94`), ARM
  architecture only, static, with our patches applied from `third_party/unicorn/`
  as numbered patch files. The patches add a small, named API (below); nothing else
  in the project includes Unicorn's private headers.
- Only `src/cpu/arm/` includes `<unicorn/unicorn.h>`.
- Licence: linking Unicorn makes the `vitaemu` program GPL-2.0. The repository gains
  a `LICENSE` and notices to match. **Which licence text the project's own files
  carry is the user's decision** (see "For the user").

### Patches to Unicorn

One flag, "system mode", set once per instance with the core's number, and these:

| Addition | Effect |
|---|---|
| system mode | guest exceptions are delivered to the guest's vectors as upstream QEMU does; the CPU starts in the secure world; an undefined instruction is the guest's, not a host error |
| set line | raise or lower IRQ or FIQ, level-sensitive |
| halted | whether the core is waiting in `wfi`/`wfe` |
| core number | MPIDR reads `0x80000000` plus the core's number; without it every core takes itself for core 0 |
| event | an event register per core: `wfe` sleeps unless it is set, `sev` sets it on every core and wakes the sleepers |
| maintenance hook | reports the guest's instruction-cache and translation-table invalidates, with kind and address. Branch-predictor invalidates alone do not make new code visible on hardware and stay no-ops |
| SCTLR's fixed bits | `0x00C50078` read as one whatever is written, as on a Cortex-A9. QEMU stores what was written, and with bit 23 clear it walks the page tables in the format before ARMv6: a good 64 KiB page then faults a quarter of the way in |
| preload engine | the one operation and the one status register SKBL uses |

`wfe`/`sev` across instances and the maintenance hook were not in the spike; stage 2
proves them.

### `ArmCore`

`src/cpu/arm/`: one class per core, implementing `Cpu`.

- `run(max)` executes at most `max` instructions and reports how many ran and why it
  stopped (budget, asleep, fault, requested).
- Memory: every RAM region of the ARM address space is handed to Unicorn by pointer
  to the same storage the bus maps, so cores and the Cmep share it. Every other
  address goes to the `Bus` through Unicorn's device and unmapped-access callbacks; a
  bus fault stops the run through `Diagnostics` with the guest pc.
- Registers for the debugger and tests: core registers, CPSR, and system registers
  by coprocessor coordinates and world.
- The model is Cortex-A9 with the ID values a Vita reports. MIDR and the cache ID
  are not in psp2; the profile carries them and STANDINS records the choice.
- Implementation-defined registers the loaders write (ACTLR, the diagnostic and
  power-control registers, PLE, the CP14 ThumbEE/Jazelle ones, PMCR): if the model
  lacks one, the patch set adds it as storage, each listed in
  `docs/hardware/cortex-a9.md`.

### Code rewritten behind a core's back

The rule: a core must not run a stale translation of code that the guest has
correctly replaced. "Correctly" is the architecture's rule: after writing code, the
guest invalidates the instruction cache, and on a multi-core system uses the
inner-shareable forms or tells the other cores.

- A core's own write is handled by Unicorn when it uses the address the code was run
  at. A write through the scratch buffer's other address (0 and `0x1F000000` are one
  memory) is not, and neither is a write by another core, the Cmep or a device.
- The maintenance hook drops translations: on the executing core for the local forms,
  on all cores for the inner-shareable forms, for the line or for everything, as the
  instruction says. Lines are dropped by physical address, at both of the scratch
  buffer's addresses.
- The same hook sends inner-shareable translation-table invalidates to every core.
  QEMU's own broadcast reaches only the instance that ran the instruction.
- Writes from outside any core need nothing more: the guest has to invalidate after
  them on hardware too. A core leaving reset starts with no translations.
- Detection. A stale translation does not announce itself, so there is a checking
  mode (`--arm-fresh`): every core drops all its translations, of code and of
  addresses, at the start of every slice. Since only one core runs at a time, a core in that mode always executes
  what is in memory. The run's digest (below) must be identical with and without
  the mode; stage 2's acceptance includes that comparison, and it is repeated in
  stages 3 and 4. A difference means the firmware relies on something the rule above
  does not cover: that is a finding, it stops the stage, and the mechanism is
  revisited. No silent fallback.

### Machine

- `VitaMachine` (new, `src/machine/`) holds the Cmep side that exists today, the ARM
  address space, the four `ArmCore`s, the shared devices and the scheduler.
  `CmepMachine` either becomes a part of it or is absorbed; the Cmep-only tests keep
  passing unchanged in behaviour.
- Devices both sides reach (pervasive, GPIO, UART, mailbox, the Cmep controller
  word, SDIF) are one object mapped in both address spaces.
- ARM address space, as far as this milestone needs it: the scratch buffer at 0 and
  at `0x1F000000` (the alias is psp2's comment, not a register: a STANDINS row);
  compatibility SRAM at `0x1C000000`, 2 MiB; DRAM at `0x40000000`; the devices below.

### Time and interleaving

- The scheduler's clock is the only clock. Each core advances it by a fixed time per
  instruction (a profile value; the real ratio between Cmep and ARM speeds is a
  STANDINS row).
- The machine always runs the processor furthest behind, for a slice.
- **ARM cores that are awake together run one instruction at a time.** SKBL's barrier
  needs it: the core that finds everyone arrived puts the count back to four and goes
  on, and the others must see the four before anybody counts down for the next barrier,
  some thirty instructions later. The trace swept slices 1 to 64: every one up to 30
  passed, 31 failed, 32 passed, most from 40 to 60 failed, and everything tried above
  64 failed. A passing length above 30 is luck, which the anti-goals rule out. One
  instruction costs nothing measurable here (the boot to 0x88 took the same time at 1
  and at 16), because cores are rarely awake together.
- **A core that is awake alone runs for the slice setting**, a number per processor
  kind. Nothing another core does can depend on it, except through `sev`, which ends
  the slice; a core it wakes goes on from the time of the `sev`. Stage 2 runs its
  acceptance at 1, 16, 256 and 4096 and the digest must be the same at all four. The
  default stays 256.
- A core asleep in `wfi` or `wfe` costs no host time: its clock follows the machine's
  until a line or event wakes it.
- The same inputs and settings give the same interleaving. A test runs the boot
  twice and compares the run's digest: each core's instruction count and the
  machine's clock at every progress code.

### Reset and release

- Writing the ARM reset register (`0xE3101000`) with the hold value keeps all four
  cores in reset; writing 0 releases all four at once, at address 0. No per-core
  release is known (STANDINS).
- The Cmep reset, until now a host call from the stand-in, becomes the register at
  `0xE0010000` that SKBL writes and polls. What it must read back is in the
  inventory; milestone 3's `cmep_reset` and second load are reused behind it.

### Devices

New or extended, each with a page under `docs/hardware/` and unit tests, each
modelling only the offsets the loaders touch, everything else a stop:

| Device | Base | Notes |
|---|---|---|
| SCU | `0x1A000000` | storage |
| Interrupt controller, CPU interfaces and distributor | `0x1A000100`, `0x1A001000` | GICv1 with security extensions: banked secure and non-secure views, groups, priorities, targets, SGIs; drives each core's IRQ and FIQ |
| PL310 | `0x1A002000` | r3p1-50rel0 register model: ID, control, auxiliary, latencies, prefetch, power, and the sync, clean-line and invalidate-by-way operations, which complete at once |
| Pervasive | `0xE3100000`-`0xE3110000` | the ARM-side offsets added to the existing model, including the self-clearing and write-one-to-clear bits the loaders poll |
| GPIO 0 | `0xE20A0000` | `+0x10` added |
| UART 0, 1 | `0xE2030000`+ | status must report idle (0x200) as well as ready |
| Timers | `0xE20B6000`, `0xE20BE000` | long timer 5: set up before 0x88, read after it; free-running on the reading processor's time (stage 3). Word timer 7 as far as it is touched |
| LPDDR2 controllers | `0xE6000000`, `0xE5880000` | the existing controller, and a second of the same kind for the development-kit branch; a second DRAM bank at `0x80000000` |
| SonyRegbus, GRAB, interconnect controls and firewalls, and from stage 3 EMC, DMAC resets and the DMAC5 keyring words | various | storage with the read-backs the loaders check; the 64-bit accesses arrive as two of 32 bits |
| Mailbox, Cmep controller | `0xE0000000`, `0xE0010000` | ARM-side access to the existing mailbox; the reset register |

**Mailbox, ARM side.** SKBL writes the command area's address to `+0x10` and then
writes 1 and polls until the word is 0. An ARM write sets bits in the word: the real
secure_kernel reads the address and the 1 together, and with a write that replaces the
word the handshake never ends (tried at the start of stage 3, 2026-12-22). Milestone 3
had assumed "replaces" (STANDINS 48).

### Tool

- `vitaemu run` continues into the ARM cores once second_loader releases them; no
  flag. It stops at the first of: a diagnostic stop, the instruction limit, or every
  processor asleep with nothing to wake it. Progress codes and UART text print as
  now, each tagged with the processor that produced it.
- `--until <code>` ends the run successfully when that progress code appears (the
  acceptance tests use it); without it, exit status is 0 only if the run reached
  the last code this build is known to reach, which each stage raises.
- `--trace` gains `arm` (exceptions, world switches, sleeps and wakes per core) and
  `irq`. `--arm-script` and the stand-in are removed in stage 3.
- `--arm-slice <n>` overrides the slice of an ARM core that is awake alone; `--arm-fresh` turns on the
  checking mode for stale translations.

### The serial banner

A console as generated has no communication processor, and SKBL then turns its default
switches on, the debug serial port among them: it prints the banner. A console made with
`vitaemu-fw console new --dip 32` has a switch set, SKBL keeps the switches it finds, and
it prints nothing. The acceptance tests use one of each.

## Stages

Each stage gets its own plan, ends with the suite green with and without the
firmware inputs, and predicts where the real loaders stop before running them.

| Stage | Result | Acceptance on the real 3.65 firmware |
|---|---|---|
| 1 | Unicorn in the build with the system-mode patches; `ArmCore`; the ARM address space; `VitaMachine` with the Cmep and core 0 on the scheduler; the devices needed to 0x83 | From `vitaemu run`: second_loader's codes, then 0x81, 0x82, 0x83 from core 0. With a debug-port console the banner is on the UART; with a release-style one it is not. Only core 0 is released in this stage: cores 1-3 are held in reset by the machine, a scaffold listed in STANDINS and removed in stage 2 (in the real sequence they wait at the first barrier, which comes after 0x83) |
| 2 | Four cores released together; `wfe`/`sev`; the cache-maintenance rule and its checking mode; MMU and caches; PL310; the rest of the pervasive, timer and firewall devices; cores awake together in step | 0x88 shown by all four cores, on both test consoles; repeatable (the digest test); the same digest with `--arm-fresh` and at slices of 1, 16, 256 and 4096 |
| 3 | Interrupt controller; Cmep reset register and ARM-side mailbox; SKBL's handshake with the real secure_kernel; the stand-in deleted | 0x89 reached; the Cmep reports 0x101 and 0x102 and answers `0x80A01` and `0x80901` with success; all four cores are in the non-secure world |
| 4 | Non-secure views; monitor calls; whatever NSKBL adds (it was memory: a development kit's gigabyte) | 0xA9 reached by all four cores on both test consoles; README and the parent design updated: milestone 4 complete. Done 2026-12-22 |

The parent design's acceptance ("0x83 with the boot message on the emulated UART,
then 0xA9") is met by stage 1 on a debug-port console and stage 4. The run ends right
after 0xA9, at core 0's write to pervasive `+0x110`: the SD host controllers from the
ARM's side, which the parent design puts in milestone 6.

## Risks, in the order they bite

1. **Thumb-2, VFP/NEON and the MMU in Unicorn's system mode** were not in the spike.
   Stage 1 begins by extending the spike's checks to them, inside the test suite,
   before any device work.
2. **Barriers and interleaving** (stage 2). Settled by the rule under "Time and
   interleaving"; a deadlock shows as every processor asleep, never as a hang.
3. **Cross-core stale code** (stage 2), as above.
4. **Hardware the loaded TrustZone modules touch** was not traced in the research.
   Stage 3's plan started with that trace; they touch the interrupt controller, the DMA
   controllers' settings, a firewall and the Cmep, all modelled since.
5. **psp2 being wrong.** Every stage predicts its stop; a different stop is a finding.
6. **Speed at small slices.** Measured in stage 2 on a Release build, for the span from
   the release to core 0's 0x88 (615,000 ARM instructions): 0.13 s at the default slice
   of 256, 0.46 s at a slice of 1, 1.8 s with `--arm-fresh`. second_loader before it
   takes 0.6 s. At a slice of 1 that is 1.3 million instructions a second, so a later
   stage that runs a few hundred million of them would take minutes there; the default
   has no such trouble as long as the cores are rarely awake together.

## Left to the builder

- How `CmepMachine` and `VitaMachine` relate in code.
- The exact shape of the Unicorn patch API and of `ArmCore`'s register access.
- Whether devices that are plain storage share one generic class.
- The time-per-instruction values, within "written in the profile and in STANDINS".
- Test layout; names of trace channels beyond the two above.

## For the user

1. **Licence.** With Unicorn linked in, the `vitaemu` program can only be distributed
   under GPL-2.0. The author proposes licensing the project's own source as
   GPL-2.0-only and adding the licence file in stage 1. Say if you want something
   else for the source (for example GPL-2.0-or-later, or a permissive licence on our
   files with the combined program still GPL-2.0).
2. **Wiki pages.** The Kernel Boot Loader page (and SLB2, eMMC/SDIF, pervasive) would
   let psp2's account be checked before code is written. Stage 1 does not need them;
   stage 3 benefits most.
