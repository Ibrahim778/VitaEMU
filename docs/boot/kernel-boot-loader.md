# The kernel boot loaders on the ARM

`kernel_boot_loader.self` holds two programs. The secure kernel boot loader (SKBL)
runs first, in the secure world, from the ARM's reset vector; it shows progress codes
`0x81` to `0x89` and then hands over to the non-secure one (NSKBL, `0xA1` onward),
which it carries as a compressed archive.

This page has two kinds of statement and keeps them apart:

- **Seen**: what the emulator observed when it ran Sony's 3.65 SKBL, unmodified, on
  ARM core 0. This covers the reset vector to progress code `0x83`. The tests in
  `tests/tests_skbl.cpp` (listed under "What runs today") pin the state at release,
  the loads, the progress codes, the mode at `0x83`, the banner's shape, the silent
  console, where the run stops (a bus fault on a read of pervasive `+0x300`) and
  repeatability. They do not assert
  the table of device accesses, the instruction counts themselves, the
  25-instruction gap or the stop's `pc`: those come from traces and runs.
- **From psp2, not yet run**: what the reconstruction of the firmware's source
  (`psp2`, AI-assisted) says about the rest, to `0xA9`. Nothing of it has been
  executed here. Where the firmware and psp2 disagree the firmware wins, and the
  difference is written down in this page.

## What the ARM finds at reset (seen)

second_loader decrypts the SELF's loads, writes the hold value `0x0001000F` to the ARM
reset register (pervasive `+0x1000`), shows `@`, and writes 0 to the register. Core 0
then starts at address 0 in secure Supervisor mode, ARM state, with the MMU off.
(Cores 1-3 are held in reset in this stage: [STANDINS](../STANDINS.md), 59.)

The SELF has four loads, not three:

| Load | Size | Where the ARM finds it |
|---|---|---|
| vector page, address 0 | 192 bytes | address 0, which is the scratch buffer at `0x1F000000` |
| SKBL code and constants, `0x40020000` | 226304 bytes | DRAM |
| SKBL data, `0x40057400` | 224 bytes | DRAM |
| the NSKBL archive, `0x50000000` | 97804 bytes | DRAM |

What each load holds is psp2's reading; the sizes and addresses are the SELF's.

At the moment of release the 192 bytes at `0x1F000000`, and at ARM address 0, equal
the load whose address is 0, byte for byte. psp2 has this as a rule for any load that
lies below `0x8000`: second_loader puts it into the scratch buffer at `0x1F000000`
plus its address. Only address 0 has been seen. The emulator maps the scratch buffer
at both addresses (STANDINS 58); what does so on hardware is not known.
second_loader's KBL parameter block ([kbl-param.md](kbl-param.md)) is in the same
buffer at `0x1F000100`, which is ARM address `0x100`; psp2's SKBL reads it there.

The instruction at address 0 is a jump: after one instruction core 0 is at
`0x40020000`, the ELF's entry point. psp2 says the page is eight such vectors followed
by SKBL's default DIP switch words at `+0x80`; only the reset vector has been executed.

## SKBL from reset to 0x83 (seen)

Every device access core 0 made, in order, on a console as `vitaemu-fw console new`
generates it. Nothing else was touched: no mailbox, no Cmep device, no interrupt, no
exception. 110566 instructions run before the write that shows `0x83`. The accesses
and values are the trace's. What the registers are and what the accesses are for comes
from psp2 and the pages in `docs/hardware`.

| # | Device | Accesses | What it is |
|---|---|---|---|
| 1 | PL310 `0x1A002000` | write `+0x100` = 0 | level 2 cache off |
| 2 | SCU `0x1A000000` | write `+0x00` = 0; write `+0x0C` = `0xFFFFFFFF`; read `+0x50`, write it back with `0xF` set; the same for `+0x54` with `0xFFF`, `+0x30` with 1; read `+0x00`, write `0x61` | off, tag RAMs invalidated, access control for all cores, on |
| 3 | pervasive `+0x2100` | read (1), write 1, read | GPIO clock gate; second_loader had already set it |
| 4 | GPIO 0 `0xE20A0000` | read `+0x00` (`0x00FF0088`), write the same; write `+0x10` = `0xFF0000` | pins 16-23 as outputs (second_loader had done that too) and enabled |
| 5 | GPIO 0 | write `+0x0C` = `0x7E0000`, `+0x08` = `0x810000` | **progress `0x81`** (6493 instructions in): the bits to clear, then the bits to set |
| 6 | pervasive `+0x000`, `+0x004` | read (`0x42`), read (0) | SoC revision and cache status |
| 7 | pervasive `+0x1124` | read (0), write 1 | UART 1 into reset |
| 8 | pervasive `+0x2124` | read (1), write 1, read | UART 1 clock gate; already on |
| 9 | pervasive `+0x1124` | read (1), write 0, read | UART 1 out of reset |
| 10 | UART 1 `0xE2040000` | write `+0x04` = 0 | off while it is set up |
| 11 | pervasive `+0x5004` | write `0x1001A` | UART 1 clock generator |
| 12 | UART 1 | write `+0x20` = 3, `+0x10` = 1, `+0x30` = 0, `+0x60` = `0x300`, `+0x40` = 0, `+0x50` = `0x77E`, `+0x64` = `0x10001`, `+0x04` = 1 | mode, control, flow control, FIFO, interrupts, FIFO reset, on |
| 13 | UART 1 | read `+0x28` until bit `0x200` | wait for the transmitter to be idle |
| 14 | GPIO 0 | write `+0x0C` = `0x7D0000`, `+0x08` = `0x820000` | **progress `0x82`** (79674 instructions) |
| 15 | UART 1 | for each character: read `+0x28` until `0x100`, write `+0x70`, read `+0x28` until `0x200`. A line feed is sent as CR then LF, each with its own wait for `0x100`, and one wait for idle after both | the banner: 232 bytes, 458 status reads (each wait is satisfied by its first read: STANDINS 55) |
| 16 | GPIO 0 | write `+0x0C` = `0x7C0000`, `+0x08` = `0x830000` | **progress `0x83`** (110566 instructions) |

A trace of device accesses cannot show memory work or system register writes; what
follows is from psp2. Between rows 2 and 3 SKBL copies its boot save area; between
rows 5 and 6 it clears its `.bss`; between rows 6 and 7 it copies the parameter block
from `0x100` and decides which DIP switches are on. It sets up the processor before
row 1 and between rows 1 and 2. How the emulator treats the implementation-defined
and auxiliary registers a boot loader writes is in
[cortex-a9.md](../hardware/cortex-a9.md).

At `0x83` core 0 is in the secure world in System mode. The reason is psp2's: its
reset code ends in System mode and calls the C code from there.

On the console that prints nothing (below) rows 1-14 and 16 are the same, access for
access, and row 15 is absent: 106146 instructions to `0x83`.

### What comes next (seen as far as the stop)

25 instructions after `0x83` core 0 reads pervasive `+0x000` and `+0x004` again and
then `+0x300`, which the emulator does not model. The run stops there with the guest's
address (`0x40038034`). In psp2 these three reads begin the next phase (the pervasive
set-up, below), so it belongs to the next stage; `vitaemu run` reports the stop as
"stopped beyond what this build models" and exits 0.

Because the two are so close, a run with `--until 0x83` at the default ARM slice
(256 instructions) shows `0x83` and the stop in the same turn of core 0; with
`--arm-slice 1` it ends at `0x83` with nothing stopped.

## Where the run differed from psp2

A prediction of the access sequence was written from psp2 before the run was traced
(SKBL's `reset.S` and `boot.c`, the system memory manager's `led.c` and `serial.c`,
the low-level I/O driver's `pervasive.c`). Compared with the table above:

- **The order, addresses and values of every access matched.** That includes the
  number of status reads per character and the two-character line end.
- **Not in the prediction, and not a disagreement:** the GPIO gate, GPIO 0's direction
  word and UART 1's gate already held the bits SKBL sets, because second_loader had
  set them. second_loader had also programmed UART 1 itself (it prints its one
  warning there); SKBL resets the port and programs it again.
- **Left open by the source and settled by the run:** whether UART 0 is started
  depends on a boot flag and on the default switch words in the vector page. It is
  not: no access to UART 0 was made on either console.
- **A detail of the reconstruction worth knowing:** in psp2 the UART's reset and gate
  calls are compiled under a macro named for NSKBL, and SKBL's build sets that macro
  as well. The firmware agrees with the build, not with the macro's name: SKBL makes
  those accesses (rows 7-9).

No difference between the firmware and psp2 was found in this span.

## The banner rule

The rule is psp2's reading of SKBL; both of its outcomes below were seen on the real
loader. SKBL prints on UART 1 when DIP switch 197 is on once it has finished deciding
the switches, and it decides them like this ([kbl-param.md](kbl-param.md) has the
list):

- **Product code `& 0xFEFF` is 1 and DIP word 1 is zero** (a test or tool unit whose
  communication processor has written nothing): SKBL ORs its default switches into
  the words, and 197 is one of them. A generated console is such a unit (product code
  `0x0101`, no communication processor), so **the console as generated prints the
  banner**, with no `--dip` at all.
- **DIP word 1 not zero** (any of switches 32-63 set): the defaults are not applied.
  On a console made with `--dip 32` and nothing else, SKBL still starts UART 1 and
  shows `0x82`, and **sends no character**.
- **Then, unless switch 203 is on, SKBL sets the debug switches itself** from switch
  159 (development mode): with 159 on it turns 197 on, with 159 off it turns 197 off
  whatever was set (psp2 adds: unless switch 129 is on; that case was not run). Seen with consoles made by the tool (not pinned by a test):
  `--dip 32 --dip 197` is as silent as `--dip 32`; `--dip 32 --dip 159` prints the six
  lines, the fifth now naming the board and version (27 characters). So on a console
  with a communication processor it is switch 159, not 197, that turns the banner on.

The banner on the generated console is six lines on UART 1, each ended by CR LF, 232
bytes in all:

| Line | Characters | What it carries |
|---|---|---|
| 1 | 51 | a rule |
| 2 | 50 | the loader's name, its firmware version word and a build number |
| 3 | 19 | the source revision |
| 4 | 37 | the build date and time |
| 5 | 18 | the communication processor's board and version, or that there is none (here: none) |
| 6 | 45 | the session ID second_loader drew for this boot: 32 hex digits |

The text itself is Sony's and is not reproduced here or in the tests, which pin the
line lengths and the SHA-256 of the first line. psp2 has further lines at a higher
debug level (chip revision, ASLR seed, memory, wake-up factor, hardware info); none
was printed.

This is the reverse of what the milestone's design assumed (a debug-port console made
with `--dip`, a silent one by default).

## What runs today

`vitaemu run` executes second_loader on the security processor and then the 3.65
SKBL on ARM core 0, both unmodified, to progress code `0x83`, and stops at the next
phase's first register. On the generated console in a debug build:

| Code | Core 0 instructions | Machine time |
|---|---|---|
| released | 0 | 267.995 ms |
| `0x81` | 6493 | 268.002 ms |
| `0x82` | 79674 | 268.075 ms |
| `0x83` | 110566 | 268.106 ms |

The security processor has run about 25.2 million instructions by the release and
sleeps from then on. Machine time is the emulator's own clock (STANDINS 60), not a
measurement of a console.

Tests (all on the real firmware, skipped without `VITAEMU_KEYS` and `VITAEMU_FW_365`):

- `skbl_reaches_83`: the four loads, the vector page at address 0, the first
  instruction, the three codes from core 0, the mode, cores 1-3 idle, the banner's
  shape.
- `skbl_silent_console`: the `--dip 32` console reaches `0x83` and no UART sends a
  byte after the release.
- `skbl_repeatable`: two runs give the same digest; at an ARM slice of 1 the three
  codes come at the same instruction counts.
- `run_command_real_to_83`: the command's report and exit status, with and without
  `--until 0x83`.

## The rest of the way to 0xA9 (from psp2, not yet run)

Everything in this section is the reconstruction's account, condensed. None of it has
been executed by the emulator, and the stage that runs each part checks it against the
firmware.

**Three things that shape the later stages:**

- All four cores are needed. Every barrier between steps waits for four arrivals, so
  the boot cannot reach `0x85` with core 0 alone.
- secure_kernel is started by SKBL between `0x88` and `0x89`, by polling the mailbox.
  Nothing touches the Cmep before `0x83` or between `0xA1` and `0xA9`.
- No storage or syscon access is made from the ARM side before `0xA9`, and every
  device wait is a poll.
  That no interrupt is taken before `0xA9` is inferred from the source, not proven.

**SKBL, `0x83` to the hand-over:**

1. `0x83` to `0x84`, core 0: pervasive set-up (hardware info and PLL configuration
   reads at `+0x300` onward, the GPU clock); timer gate and reset; memory controller
   I/O configuration; the compatibility RAM and register bus powered up, with
   bus-idle polls; boot-device gate and reset; access modes; a long timer started;
   the parameter block copied to `0x40200100`.
2. `0x84` to `0x87`, all cores with barriers: a few CP14 and CP15 registers, a
   barrier, then `0x85`; core 0 builds page tables in secure DRAM from `0x40100000`,
   maps the device windows and sets up the bus firewall; every core loads its translation registers; core 0 sets
   up and enables the level 2 cache (PL310); every core turns on its MMU and caches
   and sets its vector bases.
3. The system memory manager starts. `0x88`: the module manager and exception
   manager start; the interrupt controller is configured with FIQ and IRQ unmasked;
   the DMA controllers are reset and the keyring's non-secure access words written.
4. The TrustZone modules are unpacked into the compatibility RAM at `0x1C000000` and
   started. One of them runs the Cmep handshake: reset the Cmep, give it
   `secure_kernel.enp`'s address, wait for `0x101` and `0x102`, send the commands
   `0x80A01` and `0x80901`, then `0x1001`.
5. The cores line up through code copied into the scratch buffer, which is then
   cleared (the vector page and the parameter block at `0x1F000100` go with it).
6. Core 0 unpacks NSKBL to `0x51000000`. `0x89`. Each core enters the non-secure
   world at that address.

**NSKBL, `0xA1` to `0xA9`:**

1. The same reset code without the secure-only parts. Core 0: GPIO, `0xA1`; a monitor
   call that unmaps the secure loader; the parameter block from `0x40200100`; `0xA2`
   under the same switch test as `0x82`, with no UART register programmed; prints;
   `0xA3`; pervasive set-up; `0xA4`.
2. All cores: `0xA5`, page tables from `0x40200000`, MMU on, `0xA6`, `0xA7`.
3. System memory manager. `0xA8`: module manager, exception manager, the non-secure
   view of the interrupt controller with a monitor call handing over a shared block.
4. `0xA9`, then the kernel's modules are read from the eMMC (the first storage access
   from the ARM side).

**Known gaps in the reconstruction's account** (to settle by running): whether a write
to the mailbox's second word replaces it or ORs into it during the handshake; the
processor and cache ID values that select errata paths; what releases cores 1-3 and
what puts the scratch buffer at address 0; the hardware touched by the TrustZone
modules' own start code.
