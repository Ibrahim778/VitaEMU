# The kernel boot loaders on the ARM

`kernel_boot_loader.self` holds two programs. The secure kernel boot loader (SKBL)
runs first, in the secure world, from the ARM's reset vector; it shows progress codes
`0x81` to `0x89` and then hands over to the non-secure one (NSKBL, `0xA1` onward),
which it carries as a compressed archive.

This page has two kinds of statement and keeps them apart:

- **Seen**: what the emulator observed when it ran Sony's 3.65 loaders, unmodified, on
  the four ARM cores. This covers the reset vector to progress code `0xA9`. The tests
  in `tests/tests_skbl.cpp` (listed under "What runs today") pin the state at release,
  the loads, each core's progress codes, the mode at `0x83`, the MMU and caches at
  `0x88`, the banner's shape, the silent console, the monitor calls after `0xA1`, the
  interrupt controller at the end, where the run stops and repeatability. They do not assert the tables of device accesses, the instruction
  counts themselves or the stop's `pc`: those come from traces and runs.
- **From psp2**: what the reconstruction of the firmware's source (`psp2`,
  AI-assisted) says, where the run has not confirmed it. Where the firmware and psp2 disagree the firmware wins, and the
  difference is written down in this page.

## What the ARM finds at reset (seen)

second_loader decrypts the SELF's loads, writes the hold value `0x0001000F` to the ARM
reset register (pervasive `+0x1000`), shows `@`, and writes 0 to the register. Core 0
then starts at address 0 in secure Supervisor mode, ARM state, with the MMU off.
(All four start together: [STANDINS](../STANDINS.md), 59.)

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

Every device access core 0 made, in order (cores 1-3 make one each before `0x85`, row 1's), on a console as `vitaemu-fw console new`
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

## SKBL from 0x83 to 0x88 (seen)

The order, addresses and values are a trace's, on both kinds of console; the names and
purposes are psp2's and those of the pages in `docs/hardware`. "DK" marks what SKBL
does only on the console as generated, whose default DIP switches make it take a
development kit's branches; the `--dip 32` console skips it. "Gate" is a word at
pervasive `+0x2000`, "reset" one at `+0x1000`: each is read, written and read back.

| # | Device | Accesses by core 0 | What it is |
|---|---|---|---|
| 1 | pervasive | read `+0x000`, `+0x004`, `+0x300`, `+0x304`, `+0x308`, `+0x31A4`, `+0x3124`; write `+0x3010` = `0x30003` | revision, hardware words, clock settings |
| 2 | pervasive | gate `0x170` = 1, reset `0x170` = 0 | timers |
| 3 | DDR controller 0 | write `+0x90` = `0x07000001`, `+0x94` = `0x00EC0004` | I/O settings |
| 4 | pervasive | write `+0x30C4` = 0; `+0x2F8` and reset `0x28` = 1, gate `0x28` = 1, `+0x3C` = 0; **operation `+0x5C`** and its wait; gate `0x28` = 0, reset `0x28` = 0, `+0x2F8` = 0, gate `0x28` = 1 | the compatibility RAM is powered up |
| 5 | pervasive | write `+0x40` = 0; **operation `+0x60`** and its wait; `+0x30C0` = 0; gate `0x24` = 1, reset `0x24` = 0 | the register bus is powered up |
| 6 | SonyRegbus | write `+0x10` = `0xA` | |
| 7 | pervasive | gate `0x158` = 1, reset `0x158` = 0; read `+0x2F0` | |
| 8 | pervasive, DK | gates `0x154` and `0x174` = 1, `0x48` = 3, `0x40` = 1 and their resets = 0; gate `0x00` gains `0xE00000`; gate `0x04` = 1, reset 0; `+0x3094` = 1; `+0x48` = 0; gate `0x164` = 1, reset 0 | debug bus and other development blocks |
| 9 | DDR controller 1, DK | its settings, a 1 to each of two command registers, status until `0x11`, mode register 2 of both channels | the second bank of memory ([ddrc.md](../hardware/ddrc.md)) |
| 10 | GRAB, DK | write `+0x210` = 1 | |
| 11 | pervasive | write `+0xB0` = `0x1F3DA`, `+0xB4` = `0xFF`, `+0x10FC0` = `0x7FFFF` | access modes |
| 12 | long timer 5 | control, count 0, limit all ones, control again | started; first read after `0x88` ([timers.md](../hardware/timers.md)) |
| 13 | GPIO 0 | | **progress `0x84`** (111653 instructions) |
| 14 | GPIO 0 | | **progress `0x85`** (111915), from every core |
| 15 | pervasive | read reset `0x154` | 0: the next two rows follow ([STANDINS](../STANDINS.md), 68) |
| 16 | interconnect 5, LPDDR1 firewall | the pairs in [interconnect.md](../hardware/interconnect.md) | the debug bus's firewall |
| 17 | interconnect 3, 0, 1, 2, 4, LPDDR0 firewall | the same page; the last pair is read back | the bus firewalls |
| 18 | PL310 | twice: sync and wait, control = 0, read the ID, prefetch, auxiliary control, power, latencies. DK: bit 20 added to the auxiliary control. Then invalidate all ways and wait, control = 1 | level 2 cache set up and switched on ([arm-mpcore.md](../hardware/arm-mpcore.md)) |
| 19 | GPIO 0 | | **progress `0x86`** (175010), then **`0x87`** (175033), from every core |
| 20 | PL310 | 1152 lines invalidated by address, in `0x40125000`-`0x4012FFFF`; two syncs | |
| 21 | GPIO 0 | | **progress `0x88`** (403903), from every core |

The counts are core 0's on the console as generated. The other cores show `0x85` to
`0x88` and nothing before; each code is shown by all four within a few instructions of
each other, because a barrier comes before each. Cores 1-3 sleep in `wfe` between the
barriers: they have run about 27000 instructions each when core 0 has run 403903.

At `0x88` all four are in the secure world with the MMU and both level 1 caches on. The
translation tables are SKBL's own, with short descriptors; among them are 64 KiB large
pages, which only work on a Cortex-A9 whose SCTLR bits that always read as one do so
([cortex-a9.md](../hardware/cortex-a9.md)). Core 0 gives the preload engine one
command and reads that it is idle.

From psp2, not checked here: after showing `0x84`, on a cold boot, core 0 copies the
parameter block to `0x40200100`, where NSKBL reads it.

The barrier depends on the cores keeping step: the core that finds everyone arrived
puts the count back and goes on, and the others must see it before anyone counts down
for the next one, some thirty instructions later. A machine that runs a core for more
than that before its neighbours loses the boot in one of these barriers.

## From 0x88 to 0x89 (seen)

The same on both kinds of console. In order:

| # | Who | What |
|---|---|---|
| 1 | every core | the interrupt controller: its own interface off and on, every interrupt disabled, all in the non-secure group except 24, priorities for the first sixteen and 33, 135 and 200, the mask at `0xF8`, FIQ for the secure group ([arm-mpcore.md](../hardware/arm-mpcore.md)) |
| 2 | every core | resets and gates of the seven DMA controllers, then the two words that say which key slots the non-secure world may use ([dmac.md](../hardware/dmac.md)) |
| 3 | core 0 | error settings of the DMA controllers; long timer 5 is read from here on |
| 4 | core 0 | the TrustZone modules are unpacked into the compatibility RAM at `0x1C000000` and started |
| 5 | core 0 | one of them resets the Cmep and starts `secure_kernel` ([secure-kernel.md](secure-kernel.md), "What runs today") |
| 6 | GPIO 0 | **progress `0x89`**, from every core |

Interrupts 33, 135 and 200 are enabled on the way, and none is taken. SKBL polls the
mailbox; its interrupt, 200, is enabled only after the last answer has been read.

## From 0x89 to 0xA9 (seen)

Core 0 unpacks NSKBL to `0x51000000` and every core enters the non-secure world there.
NSKBL begins as SKBL does: core 0 alone shows `0xA1` to `0xA4`; `0xA5`, `0xA6` and `0xA7`
come from every core, and so do `0xA8` and `0xA9`. On the console as generated it
prints on UART 1; the `--dip 32` console is silent. The rest is the same on both, but
for one thing:

- **The upper half of memory.** After `0xA7` the console as generated reads and writes
  from `0x77F00000`, in the second 512 MiB: DIP switch 210, one of the default
  switches, picks a layout of the kernel's memory that reaches to `0x7FFFFFFF` (psp2).
  `--dip 32` leaves the switch off, and the loader stays in the lower half.
- **Two calls to the secure monitor**, both by core 0: one between `0xA1` and `0xA2`,
  one between `0xA8` and `0xA9`. The other cores make none.
- **The interrupt controller** gets its non-secure half between `0xA8` and `0xA9`: every
  core turns on its interface for that world, and core 0 the distributor. No interrupt
  has been raised by the end.

Then core 0 writes to pervasive `+0x110`, a setting of the SD host controllers, which is
not modelled. `vitaemu run` reports it as "stopped beyond what this build models" and
exits 0. Reading the kernel's modules from the eMMC starts there.

## Where the run differed from psp2

**To `0x83`.** A prediction of the access sequence was written from psp2 before the run was traced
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

**From `0x83` to `0x88`.** One difference was found: the DDR controller's `+0x94` gets
`0x00EC0004` where psp2 has `0x00EC0604`. psp2 was read beside the trace here, without
a prediction written first, so this comparison is weaker than the one above; the memory
work between the accesses was not compared.

**From `0x88` on.** Again read beside the trace, not predicted from psp2. The run settled
what the source left open: a write to the mailbox's second word by the ARM adds bits to
it (the shared buffer's address and the 1 after it arrive as one word). With a write
that replaces, the handshake never ends.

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
  with a communication processor it is switch 159, not 197, that turns the banner on. With 203 on it is 197
again: `--dip 32 --dip 197 --dip 203` prints the loader's and the kernel's text and goes on to the shell, while
159 brings the development kit's modules, and with them the stop at `0xE5800040`.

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

## What runs today

`vitaemu run` executes second_loader on the security processor, then the 3.65 SKBL and
NSKBL on the four ARM cores, all unmodified, to progress code `0xA9`, the last there is.
What follows it is in [kernel-start.md](kernel-start.md). The machine time is that of the
console as generated.

| Code | Core 0 instructions | Core 0 with `--dip 32` | Machine time |
|---|---|---|---|
| released | 0 | 0 | 267.995 ms |
| `0x81` | 6493 | 6493 | 268.002 ms |
| `0x82` | 79674 | 79684 | 268.075 ms |
| `0x83` | 110566 | 106146 | 268.106 ms |
| `0x84` | 111653 | 106794 | 268.107 ms |
| `0x85` | 111915 | 107056 | 268.108 ms |
| `0x86` | 175010 | 170139 | 268.171 ms |
| `0x87` | 175033 | 170162 | 268.171 ms |
| `0x88` | 403903 | 395489 | 268.428 ms |
| `0x89` | 34974986 | 34966550 | 303.103 ms |
| `0xa1` | 34981324 | 34972888 | 303.110 ms |
| `0xa2` | 36245014 | 36236594 | 304.373 ms |
| `0xa3` | 36252646 | 36242970 | 304.381 ms |
| `0xa4` | 36252790 | 36243114 | 304.381 ms |
| `0xa5` | 36252912 | 36243236 | 304.381 ms |
| `0xa6` | 36314364 | 36303345 | 304.444 ms |
| `0xa7` | 36314387 | 36303368 | 304.444 ms |
| `0xa8` | 38518916 | 37820253 | 306.675 ms |
| `0xa9` | 38590066 | 37891248 | 306.800 ms |

The security processor has run about 25.2 million instructions by the release and
sleeps from then on, except while it starts `secure_kernel` and answers its requests
(about 40 thousand more). Machine time is the emulator's own clock (STANDINS 60), not a
measurement of a console.

Tests (all on the real firmware, skipped without `VITAEMU_KEYS` and `VITAEMU_FW_365`):

- `skbl_reaches_83`: the four loads, the vector page at address 0, the first
  instruction, the three codes from core 0 and none from the others, the mode, the
  banner's shape.
- `skbl_silent_console`: the `--dip 32` console reaches `0x83` and no UART sends a
  byte after the release.
- `skbl_starts_secure_kernel`: every write either side makes to the mailbox and to the
  Cmep's reset register between `0x88` and `0x89`, and the state `secure_kernel` is left
  in.
- `kernel_starts`, `kernel_starts_silent`: MMU and caches on at `0x88`; each core's codes in
  order, the monitor calls, every core in the non-secure world at `0xA9`, the interrupt
  controller on for both worlds and idle until then, and that only the first console
  touches the second DDR controller. Then on from `0xA9`: which commands the eMMC gets
  (reading only), and where the run stops.
- `skbl_repeatable`, `skbl_slice_1`, `skbl_slice_16`, `skbl_slice_4096`, `skbl_fresh`: the
  same boot once more, at other ARM slices, and with the cores forgetting translated code
  and addresses before every turn. Each checks what `kernel_starts` does about `0xA9`,
  and leaves the digest of its run (each core's instruction count and the clock at every
  code and at the end). All but `skbl_slice_1` go on to where the first one ends.
- `skbl_same_run`: those digests and `kernel_starts`'s are one and the same, `skbl_slice_1`'s
  up to `0xA9`. ctest runs the
  others first; on its own it is skipped.
- `run_command_real_to_a9`: the command's report and exit status, with and without
  `--until 0xa9`.

## The rest of the way (from psp2)

The reconstruction's account of what the run has not shown, condensed. The stage that
runs each part checks it against the firmware.

- The monitor call between `0xA8` and `0xA9` hands the secure world a block of shared
  memory. The run shows the call, not what it means.
- SKBL's last barrier runs from code copied into the scratch buffer, which is then
  cleared; the vector page and the parameter block at `0x1F000100` go with it.
