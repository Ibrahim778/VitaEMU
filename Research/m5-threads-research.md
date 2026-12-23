# Threads, lowio and the ARM's syscon driver: what the runs showed

Date: 2026-12-23. Belongs to `docs/superpowers/specs/2026-12-23-kernel-threads-design.md`. Marks: **[seen]** in a run of the 3.65 firmware,
**[psp2]**, **[wiki]**, **[guess]**. Hex without a prefix in value columns. No key, no firmware text.

## How it was run

- A copy of master at `25d70af` (`git archive`), built Release, with copies of the consoles and images.
  Nothing in `F:\VitaEMU` was changed. Master has moved on since (78K0R work), which these runs do not have.
- pc1 is the default console, pc2 the `--dip 32` one. Unpatched they stop as the documents say:
  pc1 at `0xE5800040` after 125,456,783 instructions, pc2 at long timer 5 `+0x08` after 121,080,968.
- Trial changes: 14 counting timers with three match rules; slices cut at the next event; SPI 0 and GPIO
  1 on the ARM's bus with interrupt lines; GPIO masks that can reset to ones; a catch-all for unknown
  ARM registers that logs and can be limited to a list; quick fakes for the memory controller's start
  bit, controller 5's random numbers and "no device" on I2C; made-up answers for unknown syscon commands.
- "Exact" below means: catch-all limited to a list, everything else stops the run.

## Where each step stops (pc2)

All exact, match "one after", GPIO masks ones.

| Added so far | Stops at | Instructions (Cmep / ARM) |
|---|---|---|
| timers and slice rules | core 0 reads `E0100000`, pc 00b8a056 | 121,669,169 (28,082,595 / 93,586,574) |
| SPI 0, GPIO 1, lines | core 0 reads `E20C0000`, pc 00b8a5d2 | 121,673,481 (… / 93,590,886) |
| PWM | core 0 reads `E3101110` | 121,685,995 |
| its gates | core 0 writes `E050002C` | 121,686,082 |
| I2C set-up | core 1 writes `E8200000`, pc 005d1828 | 121,699,491 |
| memory controller | core 0 reads `E3102088` | 121,732,156 |
| that gate | core 0 reads `E5040058` | 121,732,248 |
| IFTU 2 | core 0 reads `E3100144` | 121,753,460 |
| `+0x144`, `+0x1070/74`, `+0x2070/74` | core 0 reads `E310110C`, pc 00b88476 | 121,884,355 (… / 93,801,760) |
| that reset and gate | core 0 writes `E0A20008`, pc 009ea468 | 121,884,547 |
| SPI 2 settings | core 0 writes `E041002C`, pc 009d0498 | 122,503,519 |
| controller 5 random, answered | core 0 reads `E31010B0`, pc 00b884c6 | 123,072,438 |
| `+0x10B0`, `+0x20B0`, `+0x30B0` | core 2 writes `E0510010`, pc 00b8acf2 | 130,675,166 (model's answers), 130,691,868 (made-up ones) |
| I2C, silent | core 0 reads `E0A20028`, pc 009ea34a | 143,851,270 / 143,850,111 |
| I2C, "no device" | the same register | 146,949,773 / 144,197,980 |

pc1 stops at `0xE5800040` after 125,456,783 with all of this in place.

## Same run

| Run to one stop | Slices | Instructions | List of interrupts |
|---|---|---|---|
| no alarm before it | 1, 16, 256, 4096, `--arm-fresh` | 121,673,481 each | not compared |
| two long timer 5 alarms, one word timer 0 interrupt | 1, 16, 4096, 65536, `--arm-fresh` | 142,351,169 each | identical |
| the same, slices **not** cut | 16 / 4096 / 65536 | 142,351,177 / 142,352,889 / 142,393,849 | last two differ |
| random numbers and silent I2C | 1, 16, 4096 | 143,850,111 each | identical |
| the same, not cut | 4096 | 143,852,149 | differs |
| "no device" on I2C | 1, 4096 | 146,949,773 each | identical |

Not run: any of this with the real syscon beside it.

## Timers

**Long timer 5.** The loader stops it (`2F345008`), clears it, sets the limit to all ones, starts it
(`2F34500D`). The kernel then only reads the count (high, low, high) and writes the limit, low half
first, while it runs. Interrupt 141 is taken once an alarm; 2 is written to `+0x18`, then the next limit
[seen]. Nobody read the limit, status or control [seen]. psp2: with an empty queue the limit is all
ones; the next alarm is at least 200 us ahead; suspend and resume also read control and set the count.

**First alarms** at counts 107,801 and 112,506: after `lowio`, after the first packets [seen].

**Word timer 7** (secure world, core 1, `usleep` [psp2]). Limit 30D40 (200,000), count 0, control
`DD00000D`. The handler stops it, writes 3 to `+0x14`, reads the count and wakes the sleeper only if
count > wake time; otherwise it writes the same limit and starts again [psp2, and seen as writes]:

| Match rule | Result [seen] |
|---|---|
| count equals limit, once | handler sees 200,000, sets 200,000 again, no second match: core 1 sleeps for ever |
| count at or past limit | 985,828 interrupts 135 within 500 million instructions |
| one count after | one interrupt 135, core 1 goes on (more settings to `E8200230`-`E8200244` at 560.45 ms) |

At 1 ns an instruction the handler is inside the same microsecond. A console may be slower, so this does
not prove that the hardware matches late.

**Word timer 0.** Control 200000, limit 6DF92 (450,450), control 20001D. 27 MHz [wiki] gives 59.94 Hz. It
is the display's vertical blank [psp2]. Which bit means "repeat" is not known: psp2 starts one-shot
timers with 01 or 03 and repeating ones with 1D. Interrupt 128, 3 to `+0x14` [seen].

**Clock choice** (bits 23:20): 0 = SysClock (222 MHz), 1 = 37 MHz, 2 = 27 MHz (with bits 10:8 at 0),
3 = 48 MHz [wiki, counted on a PS TV].

**After the display is up** a run is idle but never quiet: 25,838 interrupts 128 and 26,941 interrupts 141
in about 430 s of emulated time, a new alarm every 16 ms or so [seen, made-up answers].

## Interrupts

Before the PWM stop, once threads run: software interrupt 2 only. Later also software interrupt 8, and
124, 128, 135, 141, 143, 248 [seen]. The interrupt controller's set-pending, clear-pending, active and
trigger registers and the private timers were never touched, in any run [seen]. psp2's `intrmgr` has
functions for set-pending, so a later module may.

## lowio's registers, in order [seen]

- **GPIO** each port: status words read and written back, modes `+0x14 +0x18` and masks `+0x1C`-`+0x2C` read.
  Interrupts enabled: 248-254, 49-51.
- **PWM**: reads `+00 +04 +20 +24`.
- **I2C**, both: `+2C`=0100F70F, `+08`=1, `+0C`=1, `+14`=7, read `+1C`, read `+28`, `+28`=0, `+2C`=01000000,
  `+18`=5 twice, `+2C`=01000000.
- **`E8200000`**, core 1: `+00`=2051 `+04`=72233 `+08`=07725245 `+0C`=1414 `+10`=1F0704 `+14`=1F0C0F `+18`=20B
  `+1C`=6 `+38`=8C `+3C`=69462300 `+2C`=15FFF `+28`=E0000; `+24` read, written 1, read until bit 0 is
  clear. With the bit left set core 1 polls for ever. The wiki has only a name (external memory
  controller, "VRAM?"); psp2 calls the step CDRAM start.
- **`E5040058`** (IFTU 2 [wiki]): read, 108 written, read, with its gate opened before and closed after.
- **Pervasive**: `+1110 +2110 +1114 +2114`; `+2088 +1088`; `+0144`=0; `+2070 +2074 +1070 +1074` cleared.
- After it: `+110C +210C`; SPI 2 `+08`=30001 `+14`=F `+0C`=3 `+20`=0; `+10B0` 1 then 0, `+30B0`=10000, `+20B0`=1.

**GPIO masks.** With 0 after a reset each packet raised 248 and also 249, 250 and at times 251. The Cmep's
loader reads mask 0, clears bit 4 and writes it back; so does the kernel. With ones after a reset both
write FFFFFFEF, only 248 comes, and nothing else changes in the order of things [seen].

## DMA controller 5

`+2C`=07FFFFFF, `+10`, `+14`=0, `+30`=0, 16 words to `+200`-`+23C`, then `+20` = tag address with bit 0 set. The tag:
command 03003004, length 40, last in its chain. The command is "random" [wiki `dmac`]. The driver answers
interrupt 124 by reading and writing back `+28`, reading `+24` and `+4C`, writing `+28` once more [seen].

- With `+4C` = 0 or the address without bit 0, the next thing is an exception on core 2 (it reads
  `E3322100` and `E3322200`-`220C`). With the exact word written it goes on. psp2: the driver walks
  its list until an address equals `+4C`.
- Never answered: the main start-up thread waits for ever. Panel, HDMI and syscon tasks go on.
- **An incident.** The first run with the catch-all printed the 16 key words into this agent's tool
  output. They were overwritten in the trial's own logs, a search found none left there, and the trial
  now masks these registers. They are in no document. Hence the design's masking rule.

## The ARM's syscon driver

- Start: pin 3 low, pin 4 input in mode 3, its mask opened, 248 enabled, SPI 0 `+20`=0; then a task.
- A packet [seen, psp2]: pin 3 low; `+28` and `+2C` read; `+24`=600; words into `+04`; `+08`=0; `+10`=1; pin 3
  high; wait for 248. The handler: pin 3 low, clears pin 4 in all five status words, reads `+28`, `+2C`,
  `+24`, then the words from `+00`; `+10`=0. Today's `Spi` class serves all of it unchanged.
- psp2: 4 us between packets, 4 ms in start-up, 20 ms when polling.
- Commands with made-up answers: 0001, 0886 (twice), 0002, 0080 (twice), 0103, 0003, 0004.
- `SysconModel` answers "unknown" to 0886 (the driver goes on) and to 0103 (repeated without end). 0103 is
  "get multi connector info" [wiki, with a recorded answer]. An empty answer to 0004 made another endless
  loop (11,668 times), an artefact of the trial.

## I2C 1's first transfer

368.58 ms, core 2: `+08`=1, `+0C`=1, `+10`=3D, two bytes, `+14`=202 (write two bytes). 3D is `0x7A` in 8-bit
form: the HDMI transmitter [wiki]. With "no device" (status 2) the driver sends a stop, gets status 4,
tries address 3E, and goes on. Status bits and commands are measured on hardware in the wiki.

## The kit's block

`E5800000` belongs to `sdbgsdio` [psp2]: a debug channel to a host PC, started when switch 0xC1 is set
and the console is none of three other kinds. psp2 describes a valid flag at `+040`, channel control and
status from `+100`, a mailbox interrupt at `+140` and two windows. As storage the kernel waits for ever
at `+108` (`Research/m5-emmc-from-the-arm.md`). Whether another switch gives a kit without it: not looked for.

## Open

1. When the hardware's match really happens, and which control bit repeats.
2. The reset value of the GPIO masks on a console.
3. What the real syscon answers to 0886, 0103 and 0004, and how its frame times reorder packets and I2C.
4. The slice rule for an open frame: reasoned, not run.
5. What the main thread does after the SD controllers once syscon answers properly: in the trial it was
   idle by about 560 ms, with made-up answers behind it.
6. The real time of the memory controller's start, of random numbers and of I2C.
7. Only the 3.65 firmware and these two consoles were looked at.
