# Milestone 5: the syscon's own firmware

Date: 2026-12-22. Status: approved 2026-12-22.

Parent: `2026-12-21-vitaemu-design.md`, milestone 5. Evidence: `Research/m5-syscon-research.md`,
and a throwaway trial made for this design (below).

How a claim is marked:

- **[trial]** seen in the trial: the 3.65 firmware ran in a small Python interpreter, with the
  image decrypted in memory only. Its clock was about one cycle an instruction, so its times
  are approximate.
- **[psp2]**, **[wiki]**, **[manual]**: read there. The manuals are Renesas's for the 78K0R and RL78.
- **[ours]** read in this repository. **[guess, stage N]**: not known; stage N finds out.

## Intent

Today the syscon ("Ernie") is a host-written model that answers whole packets at once. After
this work it is a chip: Sony's 3.65 syscon firmware runs on an emulated 78K0R, powers the
console on when its button is held, and answers second_loader byte by byte over the SPI link.

## What the user decided (2026-12-22)

- Approach 1 below: the real 3.65 firmware on a 78K0R, with the parts no update holds generated.
- The board is `0x00416000` with firmware `0x0100060D`. The console reports that version
  instead of today's `0x01000306`.
- The update key is read by name from the user's key file, never from psp2.
- The hand-written `SysconModel` stays and can be selected.
- A dump from a development kit may replace the generated parts later. The RL78 variant comes
  only with a slim console.

Everything else in this document is the author's call.

## Goals

- On both test consoles a cold boot reaches today's end with the real syscon firmware doing
  every exchange: power-on, both handshakes, NVS, sealed reads.
- Every syscon register the firmware touches is modelled on purpose; another one stops the run.
- Runs stay repeatable, with the same digest at every ARM slice length and with `--arm-fresh`.
- The boot still works with `SysconModel`.

## Non-goals

- The resident updater, updating the syscon, and the other three boards.
- A power controller, charger, battery or motion chip that answers. Suspend, resume, real power-off.
- Saving changed NVS back into the console's directory.
- The ARM's own `syscon` driver. The link will be there for it; no boot reaches it yet.
- The RL78 variant's extra instructions.

## Anti-goals

As in milestone 4. No patched syscon code: the image is what the update holds, and only blocks
the update does not hold are filled in. No register accepted only because nobody modelled it.

## Constraints

As in milestone 4. In addition: no decrypted syscon image is written to disk by any tool or
test, and text the syscon sends on a serial port counts as firmware text. psp2 may be read with
permission. rl78prox and zeliboba have no known licence: ideas and facts only, no code.

## Approaches

1. **The real firmware on a 78K0R, missing parts generated** (chosen by the user). Real
   timing order, real error codes, real handshakes. Against: an interpreter, about 180 register
   bytes, and a power-on that takes nearly two emulated seconds.
2. **Grow the hand-written model.** Cheap, but every new answer is a guess. It stays as the
   fallback.
3. **Wait for a full dump of a development kit's syscon.** It would replace the generated parts,
   but nothing here depends on it.

## What the trial settled

- **Decryption.** Package `pervasive8-02` holds 145 blocks for this board. Decrypted as one CBC
  chain they match the package's SHA-1. So do the other three packages [trial].
- **The present blocks are enough.** 504 different call targets were seen, all in blocks the
  package holds. Two instructions read absent blocks as data: one reads block 7, for command
  `0x1100`; one reads block `0xEF` once at start. Both read erased bytes, with no harm seen [trial].
- **It idles, then powers on.** The firmware boots, starts a 4 ms tick, and waits in HALT. With
  no button press it stays off. With the button held it powers on and opens the link, with no
  chip on its I2C bus answering [trial].
- **It answers second_loader's commands.** Both handshakes pass with the user's key file, and
  sealed reads return the NVS bytes that were put in [trial].
- **Two runs of the trial ended in the same state** [trial].

## The chip and its memory

78K0R at 8 MHz, 256 KiB of flash in 1 KiB blocks, RAM `0xFCF00`-`0xFFEFF`, registers
`0xFFF00`-`0xFFFFF` and `0xF0000`-`0xF0FFF` [psp2, manual].

| Flash | Contents |
|---|---|
| `0x00000`-`0x00FFF`, `0x0C000`-`0x2EFFF`, `0x3B800`-`0x3BBFF` | from the update |
| `0x01000`-`0x0BFFF` | the resident updater: missing, left erased (0xFF) |
| `0x2F000`-`0x3B7FF`, `0x3BC00`-`0x3BFFF` | not in the update, left erased |
| `0x3C000`-`0x3FFFF` | the NVS journal, generated from the console's `nvs.bin` |
| mask ROM, entry `0xEFFF8` | the flash library: host code |

Command `0x1100` reads a version from the missing updater, at `0x1F00`. Erased, it answers all
ones [trial]. second_loader compares the low 24 bits with `0x3600` and takes the keyset 0xF path
for this value [psp2 `second_loader/snvs.c`], so nothing is written there. Whether anything
later minds is a [guess, stage 5].

## Parts

| Part | What it is |
|---|---|
| `src/firmware/syscon_update.{h,cpp}` | reads and checks the package, builds the flash image (stage 1) |
| `src/cpu/rl78/` | the 78K0R interpreter, a `Cpu` |
| `src/hw/syscon/ernie_board.{h,cpp}` | the chip's memory, clock and registers, and what is wired to them |
| `src/hw/syscon/nvs_journal.{h,cpp}` | makes the journal from `nvs.bin`, and reads it back |
| `Spi`, `Gpio` | a byte-wise slave; edges as documented |
| `VitaMachine` | a sixth processor |

### The interpreter and its time

- `run()` counts **clock cycles**, not instructions, using the manual's number for each
  instruction. Reason: the firmware's delays are loops and timer counts, and the link's speed is
  its own. A cycle at 8 MHz is 125,000 ps.
- Flash wait states, if any, are left out [guess, stage 5: a wrong value shows as a loader time-out].
- Interrupts are taken between instructions, by priority, with the manual's rule that some
  instructions hold interrupts back for one more. Four register banks; the flash library uses
  bank 3 [psp2].
- HALT ends the slice as `Sleep`. STOP was not used in the trial; it stops the run until needed.
- An unknown instruction stops the run. `0xFF` is the firmware's own way to reset the chip
  [psp2], so it resets it.

### The registers

About 180 register bytes were touched [trial]. They fall into these blocks: clock setup, ports,
pin interrupts, interrupt controller, timer units 0 and 1, real-time clock, A/D converter, DMA,
serial units, I2C, watchdog, multiplier and divider, reset flags, flash control. Rules:

- Oscillators are stable as soon as they are started.
- The RTC runs from emulated time and starts at zero. No host time enters.
- Pins that nothing drives read high. The A/D converter reads full scale. In the trial that let
  the power-on finish.
- Serial units other than the host link send into nothing. Their bytes are never shown.

### Joining the machine's one thread

The syscon becomes a sixth processor of `VitaMachine`, with its own time.

- **It takes its turn like the others.** The loop picks the processor with the smallest time, as
  now. The syscon's slice is one instruction, so it is never far ahead of the rest.
- **It keeps its own list of timed events** (tick, serial bytes, RTC). In HALT its time is that of
  its next event. Reason: a 4 ms tick in the machine's `Scheduler` would mean the machine
  always has something due, and "every processor is asleep" could never be reached.
- **A pin edge from the Cmep** carries the time it happened at. A sleeping syscon wakes at that
  time. The Cmep may by then be up to one slice (1000 instructions, 18 us at 56 MHz) ahead. A
  frame takes 300 us or more [trial], so the answer is never late for that reason.
- **It does not count** against `--max-instructions`, and its wake-ups never end another
  processor's slice. Its instruction count is reported on its own.

**End of a run.** `Asleep` means: every SoC processor is asleep, nothing is due in the machine's
`Scheduler`, and the syscon is in HALT with no frame open. The syscon signals the SoC only at the
end of a frame [psp2 `host.c`], so in that state it cannot wake anyone.

**If the link never opens:** after 5 s of emulated time without it the run stops and says that the
syscon did not power the console on.

**Repeatable** because everything the syscon sees comes from the image, `nvs.bin`, the scratchpad,
the fixed button and the machine's time. Its handshake challenge comes from a running timer, not
from a random source [psp2 `handshake.c`]. So a changed timing changes the challenge, but the same run repeats it.

### Power-on

1. The syscon starts at time 0 with the power button (P4.6, active low) already held.
2. It boots, sees no wake reason, and counts the button. Board power (P9.5) came on at about
   1757 ms, the link opened (P5.6) at 1782 ms, and P1.7 rose at 1804 ms [trial].
3. **The Cmep starts when P5.6 rises.** Reason: no line was found that is plainly "SoC reset
   released", and P5.6 is the point from which the syscon takes frames. It is a stand-in.
4. The button is let go 20 ms after P5.6. A short press also powers on, but then the wake factor is
   `00 FF`. Held, it is `14 FF`, the documented cold boot value [trial].
5. If P9.5 falls later, the SoC has lost its power: the run ends with "power off", as command
   `0x00C0` does today.

Until step 3 only the syscon runs. It was about 1.3 million instructions in the trial, asleep most
of the time.

### The link

The syscon is the clock master [psp2, wiki]. It works out a plain command's answer between byte 2
and byte 3 of the same frame [psp2], so a frame cannot be handed over whole.

- **`Spi`** gets `std::uint8_t swap(std::uint8_t from_syscon)`: takes the next byte from the
  transmit FIFO (0xFF when empty) and adds one to the receive FIFO. A swap with the port off stops
  the run. The registers do not change.
- **GPIO 0 pin 3**, the request, drives the syscon's INTP5, rising edge [psp2].
- **GPIO 0 pin 4** is the end of the frame. The syscon holds P5.7 low during a frame and sets it at
  the end [psp2, trial]. second_loader waits for an interrupt on pin 4 in mode 3 [psp2].
- **A contradiction, and how it is settled.** The wiki calls mode 3 *falling* edge and mode 2
  *rising*. P5.7 rises at the end of a frame. If the loader were woken at the start it would find
  an empty FIFO and report an error, so the wake must be at the end. Either the line is inverted
  on the way or the wiki has the names swapped; the loader cannot tell. Chosen: `Gpio` follows
  the wiki, and the board inverts the line. Reason: it adds one stand-in and contradicts no source.
- `Gpio` latches on the documented edge only. Today's "any change" would wake the loader at the
  start of a frame. `SysconModel` drives the same line the same way: busy, then done.

### Frames and speed

A frame took 320-740 us. Commands with bit 7 of the low byte set take two or more frames, because
the work happens in tasks between ticks: 4.5 ms for a simple one, 5-9 ms for a handshake's first
step, 17-21 ms for the later ones, 5-17 ms for a sealed read [trial, polling every 1 ms].

**Cost in emulated time.** Those figures add up to about 0.2 s for the loader's 45 transfers of
today. The loader itself waits 4 ms before such a frame and has a 20 ms retry delay [psp2], so
0.2 to 0.5 s is likely. At 56 MHz that is 11 to 28 million more Cmep instructions, all waiting
loops. [estimate; stage 5 measures it and adjusts the tests' instruction limits]

### I2C and the power controller

**No device answers.** Every address gets "no acknowledge".

- The firmware then tried `0xD0` (power controller) 24 times and `0xA4` (charger or battery) 7
  times, and went on. Power-on and every command second_loader needs worked [trial].
- What fails is `0x088E` (rail voltage) and `0x0888` (SD power), with result `0x22`, "device did
  not answer" [trial, psp2]. second_loader sends the first only with calibration fuses, which are
  zero here (STANDINS 42), and the second only in manufacturing mode [psp2]. So neither is sent.
- With a stand-in at `0xD0` that stores what is written and reads back `0x80`, both commands
  succeeded and power-on took 0.4 s longer [trial]. That is where to start when a program needs
  them. It is not part of this work: its register values would be guesses.

### NVS

`nvs.bin` (`0xB60` bytes) becomes the first `0xB60` bytes of the firmware's NVS; the rest, up to
`0xF80`, is 0xFF. The journal is 16 blocks from `0x3C000` [psp2 `nvs.c`]:

| Blocks | Contents |
|---|---|
| 0-3, data | a mark word, a word of ones, 31 records of 32 bytes, then at `+0x3E8` the byte 2; the rest 0xFF |
| 4-7, copies | erased |
| 8-15, spares | a mark word, a word of ones, then room for 25 changed records with their index and a "written" mark |

With this journal the firmware wrote nothing at start and gave back exactly the bytes put in
[trial]. With an erased area it formats the journal itself, which is a check on the format.

**Changed NVS does not get back to the console's directory yet.** A write goes into the run's own
copy of the flash and is lost at the end. The rule for reading it out is known: the newest spare
entry for a record, else the data block. The trial wrote a record with a sealed write and found it
that way. `nvs_journal` contains that reader, tests use it, and a later piece of work can save with
it. Reason to wait: today's boot writes nothing, and saving changes a user's console.

### The scratchpad

The console's scratchpad (`0x100` bytes, with the DIP switches) lives in the RAM the chip keeps
over a reset, at `0xFD90E`, behind a mark and a checksum [psp2]. The board fills that RAM before
the chip starts, with mark and checksum. The firmware then kept all of it, and the power-on was
the same [trial]. So `--dip` goes on working without a host shortcut into running code.

### The flash library

Sony's code calls a library in the chip's mask ROM, which no update holds. Reaching `0xEFFF8` runs
host code instead: start, erase, write, verify, blank check, information. Command and status are
passed in register bank 3, addresses in RAM at `0xF0800` [psp2, trial]. Writes only clear bits, as
flash does. Time taken is zero [guess; no effect seen]. An unknown command, or one outside the
journal's blocks, stops the run.

### What is hidden in traces and stop reports

- The value of every access to SDR00 (the link's data register) and to the I2C and serial data registers.
- All of the syscon's RAM and its register banks: they hold keys and session keys.
- Every byte of flash, and the data of flash writes. Only block numbers and sizes are shown.
- `--trace syscon` shows, for each frame: command number, sizes, result and status byte, as now.

A stop report gives the address of the instruction and the register, and no contents.

## Where the firmware comes from at run time

`vitaemu run --pup` has the update at hand. `--image` does not. So `vitaemu-fw install` also puts the
board's package into the console's directory as `syscon_update.bin`, **as it is in the update, still
encrypted** (only the SCE container around it is removed), and each run decrypts it in memory. Reason: one path for both, no decrypted firmware
on disk, and the key file is needed for a run anyway.

`--syscon firmware|model` selects. The default is `firmware`. When the package or the key is missing
the run does not start; it says what is missing, and that `install` or `--syscon model` is the way
out. It never falls back by itself. The first lines of a run say which syscon is used.

## STANDINS

New rows, from 83 (78-82 belong to the eMMC work):

| # | Stand-in | Stage |
|---|---|---|
| 83 | Flash the update does not hold is erased, the updater included. Command `0x1100` answers all ones | 1, 3 |
| 84 | The mask ROM's flash library is host code and takes no time | 3 |
| 85 | Oscillators start at once; instruction times are the manual's, without wait states; the RTC starts at zero | 2, 3 |
| 86 | The power button is held from time 0 until 20 ms after the link opens | 3 |
| 87 | Nothing answers on the I2C bus | 3 |
| 88 | Undriven pins read high, the A/D converter full scale, other serial ports go nowhere | 3 |
| 89 | The NVS journal and the kept RAM are generated from `nvs.bin` and the scratchpad; changed NVS is lost at the end of a run | 3 |
| 90 | The Cmep starts when P5.6 rises; no reset line was found | 5 |
| 91 | GPIO 0 pin 4 is P5.7 inverted | 5 |

Changed rows: 7 and 62 (how the stores reach the chip), 33 (documented edges; levels still latch
nothing), 40, 44 and 45 (true only with `--syscon model`; the real firmware confirmed the zeros of
44 [trial], and refuses a sequence number that does not follow, result `0x14` [trial]), 42 (what
the firmware would answer).

## Documents

`docs/hardware/ernie.md` grows the chip, its memory, the journal and the power-on.
`docs/hardware/syscon-model.md` says it is the alternative. `docs/boot/key-material.md` gets the update
key's headings. `docs/boot/kbl-param.md`: the fields that change.

## Stages

> **Changed in stage 3's plan** (`../plans/2026-12-23-milestone-5-stage-3-ernie-board.md`), after
> measuring: a first start writes 28 records behind the console's NVS, a second start nothing; the link
> opens at 1745 ms; the A/D converter and the other serial ports stop the run when used; DMA and serial
> transfers belong to stage 4; `0xFF`, the chip's reset, ends the run.

A plan for each. Each ends with the suite green with and without firmware, and writes down
beforehand where the real firmware is expected to get.

| Stage | Adds | Checkable end |
|---|---|---|
| 1 | key by name, package, checksum, flash image | `vitaemu-fw syscon <PUP>` lists the four packages as good; the image's vectors all point into present blocks |
| 2 | the interpreter, every instruction tested | the real image runs from its reset vector to the first register nobody modelled. Measured later: that is 3 instructions, so stage 2's plan adds a run in step with the trial, from reset to the handshakes |
| 3 | the board: registers, flash library, journal, kept RAM, button | alone, with the button up: off, idle, no flash write at a second start, two runs the same. Button held: link open, near 1.8 s |
| 4 | the link, with a test program as the SoC | versions, wake factor `14 FF`, both handshakes, NVS, scratchpad, a sealed read and a sealed write read back from the journal |
| 5 | the sixth processor, `Spi`, `Gpio`, install, `--syscon` | both consoles reach today's end with either syscon; same digest at slices 1, 16, 256, 4096 and `--arm-fresh` |

**What changes for the kernel boot loader in stage 5.** The version, the build date and the answers to
`0x0003`, `0x0100` and `0x0800` go into its parameter block. The trial gave zeros, `FF FF FF 74` and
`60 00` for those three. Tests that pin these fields get one set of values for each syscon.
Whether a loader or a kernel module acts on them is a [guess, stage 5].

## Tests

- **Without firmware.** Stage 1: made-up packages under a made-up key. Stage 2: each instruction
  from the manual's tables, with flags and cycles; interrupts; banks. Stages 3-5: small 78K0R
  programs assembled by a helper in the tests, as for the MeP and the ARM: a tick that wakes HALT, a DMA
  transfer, a byte-wise link partner, a program that opens the link so that the Cmep starts.
- **With firmware** (`VITAEMU_FW_365` and `VITAEMU_KEYS`): the ends of the stages above. They check numbers,
  sizes and pass or fail. They print no contents.
- **By hand, outside the suite:** random instructions, run here and in GDB's simulator, as a second opinion on
  the interpreter. (Changed in stage 2's plan: this was programs from GCC's rl78 target, which reach fewer flags.)
- The existing `SysconModel` tests stay. Boot tests run with both syscons where they are quick; the
  slice tests run with the firmware only.

## Risks, in the order they bite

1. **A wrong flag or carry in the interpreter** shows up far away, as a failed handshake. Hence every
   instruction is tested in stage 2, before the firmware is asked anything.
2. **Real cycle counts differ from the trial's.** The order of tasks may change, and with it the
   power-on time. The tests check a range (1.5 to 2.5 s), not the trial's numbers.
3. **The loader's polling meets real answer times.** It is the first time its retry paths run.
4. **A parameter that changes the kernel's way.** Then the two syscons end at different places. The
   difference is written down; the model is not bent to hide it.
5. **Host time.** The interpreter's work is small (about 0.4 million instructions for a second of
   idling [trial]). The Cmep's waiting loops are the larger part.

## Left to the builder

- Table or switch in the interpreter; whether the syscon's memory uses `Bus`.
- How register blocks are split into classes; test helper names.
- Whether level modes in `Gpio` stop the run or only latch nothing.

## For the user

Nothing decided is asked again. Look hardest at these:

1. **The Cmep starts when the link opens** (row 90). It is a rule made for the emulator.
2. **No power controller answers** (row 87). Right for today's boot. A later module that switches the SD
   card's power will need one.
3. **Changed NVS is not saved.** Nothing writes it today.
4. **The firmware becomes the default**, and a console installed before this work must be installed
   again or run with `--syscon model`.
5. **The encrypted package is copied into the console's directory.**
