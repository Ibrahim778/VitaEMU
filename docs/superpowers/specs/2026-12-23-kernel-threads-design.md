# The kernel's threads, lowio and the ARM's way to the syscon

Date: 2026-12-23. Status: draft, for the user to approve.

Parent: `2026-12-21-vitaemu-design.md`. It follows `2026-12-22-emmc-from-the-arm-design.md` and
meets `2026-12-22-milestone-5-syscon-design.md` (see "Where this meets the syscon design").
Evidence: `Research/m5-threads-research.md`, from a throwaway copy of master at `25d70af`.

Marks: **[seen]** in a run of the 3.65 firmware, **[psp2]**, **[wiki]**, **[manual]**,
**[guess]**. "Seen" for a value the trial itself invented (an answer, a delay) says only that the
firmware went on with it.

## Intent

Today the `--dip 32` console stops when the kernel sets its first alarm, just after the 13 core
modules. After this work its threads run, `lowio` (GPIO, PWM, I2C, video memory) starts, and the
kernel's own `syscon` driver exchanges its first packets with the syscon.

## Goals

- Timers that count and interrupt, as far as this boot uses them.
- The kernel's `lowio` and `syscon` modules start on the `--dip 32` console, by their own code.
- The ARM drives the byte-wise link of the syscon design, with real answers.
- Same run at any `--arm-slice` and with `--arm-fresh`, now with timer interrupts in it.

## Non-goals

- The kit's debug hardware at `0xE5800000`. The default console stays stopped there.
- A picture: the panel's data, the display controllers. No panel answers.
- I2C devices, writing or reading. Video memory itself.
- DMA controller 5's encryption, hashes and keyring; it only makes random numbers here.
- Timers this boot does not start; suspend and resume.

## Anti-goals

As before: no patched guest code beyond STANDINS 6, and no register accepted only because nobody
modelled it. The trial had a catch-all. The stops predicted below come from runs where the
catch-all was limited to the exact registers this design lists.

## Constraints

As in the two designs above. One is new: **no key may reach a trace.** The kernel writes 16 words to
DMA controller 5's key registers (`+0x200` to `+0x23C`). `+0x200` to `+0x2FF` is masked in traces and
stop reports in a commit of its own, before the block is mapped any further.

## Approaches

1. **What the run touches, in four stages, the last two after the syscon chip** (recommended).
   Each block gets the settings seen and stops at any other. Stages 1 and 2 need nothing from the
   syscon work and can be built beside it. Against: some small blocks are modelled only so far as
   they are set up, and get a second visit later.
2. **Everything now, over today's `SysconModel`.** The driver does run over it [seen], but the model
   does not know `0x0886` and `0x0103`, and the kernel repeats `0x0103` without end [seen]. Made-up
   answers get further, and then an empty answer to `0x0004` makes another endless loop [seen]. We
   would be inventing answers that the approved design gets from Sony's code. Rejected.
3. **The alarm only.** One small stage, a clear stop at `lowio`. Rejected as the whole plan: no
   alarm goes off before that stop, or before `syscon`'s first packets [seen]. The timer would
   be finished without the firmware having tested it.

## What happens in order

Times are emulated, on the `--dip 32` console, at 1 ns an ARM instruction. All [seen] unless marked.

1. **Threads.** The kernel sets long timer 5's limit while it counts, low word first. The four
   cores then send each other only software interrupt 2. No private timer, no set-pending or
   clear-pending register is used, up to the end of the longest run (430 s of emulated time).
2. **lowio** (360.42 to 360.60 ms), in this order:

   | Block | What it does |
   |---|---|
   | pervasive | reads words that exist already |
   | GPIO 0, then 1 | clears status, reads modes and masks, enables ten interrupts |
   | PWM `0xE20C0000` | reads two words of each channel |
   | I2C 0 and 1 | clock, reset, clears the queues, sets speed 5. No transfer |
   | memory controller `0xE8200000` | core 1, secure world: 12 settings, starts, waits for the start bit to clear |
   | word timer 7 `0xE20BE000` | core 1, secure world: sleeps 200 ms, interrupt 135 |
   | IFTU 2 `0xE5040058` | one word, `0x108` |
   | pervasive | six clock and reset words, and `+0x144` |

3. **syscon starts** (just before 360.60 ms): it takes pin 4 of GPIO 0 (mode 3, interrupt 248),
   writes 0 to SPI 0 `+0x20`, and leaves the talking to a task.
4. **What comes before its first packet:**
   - the panel's bus, SPI 2: clock and four settings (360.60 ms);
   - word timer 0: 450,450 ticks of 27 MHz, repeating, so 59.94 Hz (360.79 ms);
   - DMA controller 5: 64 random bytes, one tag, interrupt 124 (360.91 ms). Without an answer the
     main start-up thread stops here for good;
   - pervasive `+0x10B0`, `+0x20B0`, `+0x30B0` (361.19 ms), and the three SD controllers again,
     with nothing new.
5. **syscon talks:** `0x0001`, `0x0886`, `0x0002`, later `0x0080`, `0x0103`, `0x0003`, `0x0004`.
6. Between packets I2C 1 sends 2 bytes to address `0x3D` (368.6 ms), the HDMI transmitter [wiki].
7. **The first alarm** goes off at count 107,801, then the panel gets its first data (about 380 ms).

## Parts

### The timers

One class, `SocTimer`, replaces `LongTimer` and `IdleTimer` for all 14 timers, plus word timer 7.
Long: count `+0x00/04`, limit `+0x08/0C`, status `+0x18`, control `+0x1C`. Word: limit `+0x00`,
count `+0x04`, control `+0x08`, status `+0x14` [wiki, psp2, seen].

| Question | Rule | Mark |
|---|---|---|
| Counting | control bit 0; bits 23:20 the clock; bits 31:24 the divider less one | wiki |
| Words taken | `0x2F345008`, `0x2F34500D` (1 MHz); `0xDD00000D` (1 MHz); `0x00200000`, `0x0020001D` (27 MHz, repeating); 0. Any other stops the run | seen |
| A limit written while it counts | taken at once, each half by itself | seen |
| When it interrupts | **one count after the limit** | guess, see below |
| Limit all ones in a long timer | nothing is due | psp2 |
| Limit already passed | nothing; the kernel asks for 200 us ahead at least | psp2 |
| Status | stays set until ones are written: 2 from the thread manager, 3 from others | seen |
| Repeating (`0x0020001D`) | count back to 0 at the match | psp2 |
| Interrupts | 128 + n for word timers, 136 + n for long ones (135, 141 and 128 seen) | wiki, seen |
| Reading limit or status; writing the count while it runs | stops the run | nobody did it |

**Why one count after.** Word timer 7's handler wakes a sleeper only if the count is *greater* than
its wake time, and otherwise sets the same limit again. The trial tried three rules. "Equal" left core
1 asleep for ever. "Equal or more" gave 985,828 interrupts in a row. "One after" worked. On a console
the handler may simply be slow enough for the count to have moved on.

### Time and slices

- **A slice ends at the next event** in the `Scheduler`, for every processor.
- **Setting an alarm ends the slice** of the core that did it, as waking a core does now.

Without these two rules the interrupt arrives late by an amount that depends on `--arm-slice`.
Measured, to one stop with two alarms before it: with them, slices 1, 16, 4096, 65536 and
`--arm-fresh` gave the same instruction count and the same list of interrupts; without them 16, 4096
and 65536 gave three different counts. No slowdown was visible in a single timing (5 s both ways).

### GPIO

- Port 1 (`0xE0100000`) and SPI 0 (`0xE0A00000`) also on the ARM's bus: the same objects.
- Each port drives five interrupts, one for each status word: high while an unmasked bit is set.
  Port 0: 248-252. Port 1: 253, 254, 49, 50, 51 [psp2; seen being enabled, 248 seen working].
- **The masks are all ones after a reset** (today 0). With 0, each packet also raised 249 to 251.
  With ones only 248 comes, and both second_loader and the kernel write `0xFFFFFFEF`, which is
  "open pin 4 and nothing else" [seen; the reset value itself is a guess].

### Blocks that are only set up

Taken with the values in the research file, a stop at any other:

| Block | Model |
|---|---|
| PWM | four words that read 0; a write stops the run |
| I2C 0, 1 | the setting-up above; `+0x1C` and `+0x28` read 0. A transfer stops the run until stage 4 |
| memory controller | 12 settings; the start bit `+0x24` clears at once |
| IFTU 2 | one word |
| SPI 2 | `+0x08`, `+0x0C`, `+0x14`, `+0x20`; no data |
| pervasive | storage: `+0x144`; resets `+0x1070 1074 1088 10B0 110C 1110 1114`; clocks `+0x2070 2074 2088 20B0 210C 2110 2114`; `+0x30B0` |

### DMA controller 5, on the ARM's side

One operation: a chain of one tag with command `0x03003004`, random numbers. It fills the target
from the repeatable generator the Cmep's side uses, takes no time, sets `+0x28` bit 0 and raises
interrupt 124. **`+0x4C` must give back the tag address exactly as it was written, bit 0 included**:
the driver looks for that value in its list, and with a cleaned address it ran into an exception
[seen]. `+0x24` reads 0. Any other command, or a second tag, stops the run.

### The ARM's end of the syscon link

- `Spi` needs no new register: eight packets went through today's class unchanged [seen].
- An ARM write that moves pin 3 carries the core's time and ends its slice.
- **While a frame is open, a lone ARM core runs in slices of 256 instructions, whatever
  `--arm-slice` says**, as it does now beside an awake Cmep. Otherwise it could run past the
  syscon's answer by an amount that depends on the option. *Reasoned, not run:* the syscon is not in
  master yet.

### I2C with nobody there (stage 4)

A write answers with status bit 1, "the device did not answer"; a stop with bit 2; interrupts 142
and 143; writing the status back clears it [wiki, measured on hardware]. No time passes. With this
the driver went on [seen]. A read, or a stop reported as an error, stops the run.

### The kit's block, and the end of a run

- **`0xE5800000` is not worth modelling.** It is the window of a debug channel to a host PC
  [psp2]. As plain storage it makes the kernel wait for ever at `+0x108` [seen, earlier trial]: a
  partner has to answer. We would be inventing a PC program to test it with. A retail-like path
  exists already with `--dip 32`.
- **"Every processor is asleep" stays the rule, and becomes rare.** With an empty queue the kernel
  sets the limit to all ones [psp2], so nothing is due and the run ends as now. But word timer 0
  repeats from 360.79 ms on, so from stage 3 a run ends at a stop or at its budget. In the longest
  trial an idle console went on at 60 interrupts a second. No new option is proposed.

## STANDINS

| # | Stand-in | Stage |
|---|---|---|
| 92 | A timer interrupts one count after its limit | 1 |
| 93 | Only five control words are known; the bits between the clock and "run" are not understood; the repeating one is the timer that starts again from 0 | 1, 3 |
| 94 | GPIO interrupt masks are all ones after a reset | 2 |
| 95 | PWM, IFTU 2 and SPI 2 keep settings and do nothing | 2, 3 |
| 96 | The video memory controller is ready at once, with no memory behind it | 2 |
| 97 | New pervasive words are storage; nothing is held in reset or without a clock | 2, 3 |
| 98 | DMA controller 5 makes random numbers only, in no time, from a repeatable generator | 3 |
| 99 | An ARM core alone runs 256 instructions at a time while a syscon frame is open | 3 |
| 100 | No device answers on I2C 0 and 1; transfers take no time | 4 |

Changed: 74 and 81 go (92 and 93 replace them); 72 (controller 5); 33 (masks beside modes). 73
stays: still no edge-triggered interrupt and no private timer.

## Documents

`docs/hardware/` pages `timers`, `cmep-io` (GPIO, SPI), `dmac`, `pervasive`; a new `lowio-blocks` for
PWM, I2C, IFTU 2 and the memory controller. `docs/boot/kernel-start.md` goes on to the new end.

## Stages

A plan for each. Before the firmware runs, each stage writes down its expected stop. Instruction
counts are those of the trial, `--dip 32`. The default console must not move: `0xE5800040` after
125,456,783 instructions in every stage [seen with stages 1 to 3 in place].

| Stage | Adds | The `--dip 32` console then stops at |
|---|---|---|
| 1 | timers, slice rules | the first read of GPIO port 1, `0xE0100000`, by core 0 after 121,669,169 instructions |
| 2 | GPIO, SPI 0 on the ARM's bus, the blocks `lowio` sets up, word timer 7 | pervasive `+0x110C`, the panel bus's reset, after 121,884,355. `lowio` is done, `syscon` has started, no packet yet |
| 3 | SPI 2's settings, word timer 0, random numbers, the ARM's end of the link | I2C 1's address register `0xE0510010`, first transfer, after `0x0001` and `0x0886`, probably `0x0002` too |
| 4 | I2C with nobody there | SPI 2 `+0x28`, the panel's first data, after **two real alarms** and one 60 Hz interrupt |

- **Stages 1 and 2 can start now.** 3 and 4 wait for stage 5 of the syscon design.
- **Stages 3 and 4 have no exact count.** The trial's syscon answered in no time (130.7 and 144 to 147
  million instructions, depending on the answers). A real frame takes 0.3 to 0.7 ms, so packets and
  the I2C transfer may change places. The stop's address is the prediction, not the count.
- Stage 4 is where the firmware itself first tests the alarm.

## Tests

- **Without firmware**, each seen failing first: every row of the timer table; an alarm that wakes a
  sleeping core, at slices 1, 16 and 4096 with the same count; a guest handler that compares as word
  timer 7's does; GPIO lines, masks and all ten numbers; one random tag and its stops; the I2C
  answers; each set-up block's values and stops; the key registers masked in trace and stop report.
- **The link**, small ARM and 78K0R programs: one packet with one core awake, and with all four.
- **With firmware:** each stage's stop on `--dip 32`; the default console's old stop; from stage 3 the
  order of command numbers, never their contents.
- **Same run:** digest at the new end at slices 16 and 4096 and with `--arm-fresh`; slice 1 by hand.

## Where this meets the syscon design

1. **Order:** its stage 5 (the chip in the machine) comes before stage 3 here. It changes `Gpio` too:
   whoever is second rebases. Its stage 5 ends at "today's end", which stage 1 here moves.
2. **It lists the ARM's driver as a non-goal.** This work is that piece.
3. **Pin 4:** its choice (documented edge, line inverted on the board) suits the kernel, which uses the
   same mode 3 as second_loader [seen]. The mask's reset value is new to it.
4. **Edges:** it speaks of edges from the Cmep. The same must hold for the ARM: time carried, slice
   ended. Its rule "the syscon's wake-ups never end another's slice" can stay, because of row 99.
5. **`--syscon model`** gets no new answers. The kernel then repeats `0x0103`; the document says so.

## Risks, in the order they bite

1. **The match rule is wrong.** Row 92 fits one handler. A driver that reads the count at the match
   would see a difference of one.
2. **An unknown control bit matters** for a timer started later. It stops the run, so it is visible.
3. **The syscon firmware refuses or delays a kernel command** (`0x0886` is not described anywhere
   we have). Then stage 3 ends earlier, at a place worth knowing.
4. **The kernel dislikes the "no device" answers** later on, at the panel or HDMI. After stage 4.
5. **Emulated time is not a console's** (1 ns an instruction). Orders that depend on it, like
   packets against I2C, may differ from hardware. Tests avoid them.

## For the user

The decisions to look at hardest:

1. **Order of work:** stages 1 and 2 now, beside the syscon chip, and 3 and 4 after its stage 5.
2. **Row 92**, one count after the limit: a guess made because the firmware needs it.
3. **Leaving the default console stopped** at the kit's debug hardware for good, with `--dip 32` as
   the console that goes on.
4. **Stage 4.** It is a little past "lowio, then syscon", but without it no real alarm is tested.
5. **Random numbers from controller 5** before anything else it can do, and masking its key registers first.
6. **Runs that no longer end by themselves** once the 60 Hz timer runs.
