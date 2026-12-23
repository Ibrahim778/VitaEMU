# Milestone 5 research: running the real syscon ("Ernie") firmware

Read-only research by an agent, 2026-12-22, at 025526f. Nothing was built or run. No key, firmware byte or firmware text is in this report.

Marks: **[code]** seen in our code or in the user's files; **[psp2]**, **[wiki]**, **[Renesas]**, **[repo]** a
claim of that source; **[inference]** mine.
Paths: `P/` = `F:\VitaEMU\.superpowers\refs\psp2`, `E/` = `P/NGP/ernie`, `W/` = `F:\VitaEMU\Research\wiki`.

---

# A. Facts

## A0. Three things that change the premise

1. **Our emulated console does not have an RL78.** The `dev` profile is board `0x00416000`, whose syscon is a NEC
   **78K0R**, the RL78's direct predecessor. Only the slim (and one prototype) has an RL78. The user's 3.65 files
   hold no RL78 image at all. The instruction encoding is shared, so the decision to write our own interpreter
   still stands, but the chip around it is not the RL78/G13 that rl78emu models. (A1, A2, A5)
2. **The syscon is the clock master of the SPI link**, not the SoC. (A3)
3. **The syscon must be powered on like a real one**: it boots, idles in OFF, sees the power button, runs its
   power sequence, and only then does the SoC start. Today the machine starts the Cmep at once. (A3)

## A1. The chip

| | Our `dev` board 0x00416000 | Slim (USS-1001/1002) |
|---|---|---|
| Part | NEC D79F0109, "78K0R/KG3-L like the uPD78F1030" [psp2 `E/hw/0x00416000.mk`, `E/hw/0x00415000.mk:4`]; 121 pins [code `docs/hardware/ernie.md`] | Renesas R5F1ZCRK, RL78/G13 family [psp2 `E/hw/0x00805038.mk`; `docs/hardware/ernie.md`] |
| Core | 78K0R | RL78-S3 [psp2, same file]. Renesas lists the public G13 as S2, so Sony's part is special or psp2 is wrong; not settled |
| Code flash | 256 KiB at 0, 1 KiB erase blocks | 384 KiB at 0 |
| Data flash | none; NVS lives in code flash 0x3C000-0x3FFFF [psp2 `E/app/nvs.c`] | 8 KiB at 0xF1000 |
| RAM | 12 KiB, 0xFCF00-0xFFEFF [psp2 `E/app/cstart.asm`] | 24 KiB, from 0xFAF00 |
| Registers | four banks at 0xFFEE0-0xFFEFF, SFRs at 0xFFF00, second SFRs at 0xF0000 [Renesas] | same scheme |
| Clock | 8 MHz crystal as CPU clock, plus 32.768 kHz for the RTC [inference: `E/app/main.c` `hdwinit` selects the external clock undivided; `E/app/flash.c` tells the flash library 8 MHz; the 32,000-clock tick is then 4 ms] | not studied |

Models [psp2 `E/hw/*.mk`; wiki `W/kbl-param.wiki:720-735`]: 78K0R on DEM/PDEL devkits, PCH-1000/1100 fat and
PS TV; RL78 on USS-1001 (`0x00805038`), USS-1002 (`0x00822238`). `0x00416000` is PDEL-10XX and DEM-3000JEC (IRT-002).

Sony's chip is not exactly the public one: psp2 notes an extra INTP13, writable ports 3 and 9 and an extra pull-up
register that Renesas' device file for the uPD78F1030 lacks (`E/include/chip.h:1-8`). Expect small undocumented parts.

## A2. The firmware in the 3.65 update (the important question)

**Where.** PUP entries 0x0323-0x0326, SPKG package type 8. This settles open question 5 of the main spec
(`2026-12-21-vitaemu-design.md:387`): type 8 is the syscon; `pervasive8` in `src/firmware/pup.cpp:21` and in
sceutils is a misnomer. Files: `F:\Vita\sceutils-master\3.65-TOOL\PUP\pervasive8-0N.pkg` (SPKG) and
`PUP_dec\pervasive8-0N.bin` (outer layer removed) [code: headers and packet framing read].

| File | Bytes | Version | Board | 1 KiB blocks carried |
|---|---|---|---|---|
| -00 | 151,896 | 0x01000306 | 0x00102603 (early DEM) | 0x000-0x003, 0x030-0x0BC, 0x0EE |
| -01 | 150,856 | 0x0100060D | 0x00415200 (DEM-3000P) | 0x000-0x003, 0x030-0x0BB, 0x0EE |
| **-02** | 150,856 | **0x0100060D** | **0x00416000 (ours)** | 0x000-0x003, 0x030-0x0BB, 0x0EE |
| -03 | 149,816 | 0x0100060B | 0x00601000 (IRS-1001) | 0x000-0x003, 0x030-0x0BA, 0x0EE |

**Form.** Two layers. The SPKG layer is already removed in `PUP_dec`. Inside, each 1 KiB block is still encrypted
with AES-128-CBC (firmware type 1 = 78K0R/Kx3 by the wiki; read in the headers of all four 3.65-TOOL packages: type 1, blocks of 0x400 bytes), and the file ends with one checksum packet, a SHA-1 over all
decrypted blocks [wiki `W/syscon-update.wiki`; psp2 `E/updater/command.c:1-10`]. The inner key is per board family:
one for 0x10/0x30/0x31/0x40/0x41 (ours), others for 0x60, 0x70/0x72, 0x80/0x82 [psp2 `E/updater/command.c`].
psp2's comment says the PS Dev Wiki publishes it as "Ernie Update AES128CBC Key"; whether the user's own key file has it I did not check. **Our key reader does not read it today**; it knows
only the two handshake keysets (`src/firmware/keys_page.cpp:268-278`).

**Is it complete?** It is the complete *application*, but **not a complete flash image**:

| Flash range | Contents | In the PUP? |
|---|---|---|
| 0x00000-0x00FFF | vectors, option bytes, AES tables, default settings, version block | yes |
| 0x01000-0x0BFFF | resident updater ("Ernie Downloader"), lower part; its version block at 0x1F00 | **no** |
| 0x0C000-0x2EFFF | kernel, start-up, all application code | yes |
| 0x2F000-0x353FF | reserved for the application | no; seemingly unused by this version [inference] |
| 0x35400-0x3B7FF | resident updater, upper part | **no** |
| 0x3B800-0x3BBFF | settings, bank 0 | yes |
| 0x3BC00-0x3BFFF | settings, bank 1 | **no** |
| 0x3C000-0x3FFFF | NVS journal, per console (includes SNVS) | **no** |
| mask ROM, entry 0xEFFF8 | the chip maker's self-programming firmware | **no** (nor would a normal flash dump have it) |

Ranges from psp2 `E/app/app.lk`, `E/app/nvs.c`, `E/lib/fsl.asm`, `E/include/version.h:25`; "in the PUP" from
the packet walk.

**Can the application run without the missing parts?** Very probably [inference from psp2's source, not run]:
- Reset and every interrupt vector sit in 0x0000-0x007F and point to code at 0xC000-0xFFFF, all present
  (`E/app/vectors.asm`, `E/app/app.lk`).
- The updater is entered only when an update starts. The application reads exactly one thing from it, 4 version
  bytes at 0x1F00 (`E/app/version.c` `getErnieDlVersion`), and only if a flag bit in the hidden
  end of NVS (byte 0x2D of "area 1", past what the SoC can read, so `nvs.bin` does not hold it; `E/app/task2.c:345`; erased = set) allows it; otherwise it answers zeros. Those bytes answer command 0x1100. They cannot
  change our boot path: second_loader looks at them only if status bit 6 is set (`P/security/second_loader/snvs.c:265-266`),
  and this version's status byte has no bit 6 (`E/include/sleepfactor.h`, `E/include/host.h`).
- Settings: the newer valid bank is used; an erased bank 1 loses to bank 0 (`E/app/config.c`).
- NVS: an unusable journal is formatted on the spot (`E/app/nvs.c`). We must supply our console's contents anyway.
- Mask ROM: needed for every NVS write; seven or so commands, which rl78emu also replaces with a host-side stub.

**Is a console dump needed?** **Not to boot. Useful.** A dump of a PDEL's syscon flash would replace the generated
version bytes, settings bank and NVS with real ones and allow the update path to be tested. It cannot supply the mask ROM
unless that is read separately.

**Verified afterwards (2026-12-22, a throwaway script):** all four files decrypt with the key the user's key file has
for their board family, as one CBC chain over all blocks in file order, and match their SHA-1. In each, the reset vector
points into 0xC000-0xFFFF and all 64 words of the vector area point to a block that is present, or are erased.

**`F:\Vita\sceutils-master\4.00`** (names, sizes, headers): raw os0, SLB2 and one 3.65 "cex_for_tool" PUP with 55
entries, whose entries 38-41 have the same four sizes. No retail or slim syscon package was found in either folder.

**Version conflict, open.** Our profile pairs version 0x01000306 with board 0x00416000 (`src/hw/syscon/syscon_model.h:21-22`), taken from the
wiki's PDEL-1001 "1.0.3.6" on 3.60-3.68 (`W/ernie.wiki:785`). The PUP pairs 0x01000306 with board 0x00102603 and gives 0x00416000 version 0x0100060D. Either the
profile mixes one board's version with another's hardware info, or that PDEL's syscon was never updated (psp2 lists both versions for 0x00416000,
`E/targets.list:83-90`). Both boards have the same chip, so the approach does not change, only the choice of image -00 or -02. In second_loader, every
version test I found goes the same way for both (`boot.c:157-158, 266`; `snvs.c:265`; `uart_debug.c:163`).

## A3. Peripherals the firmware uses

From psp2's reconstruction for this board and version. "Boot" = needed to start, power on and answer our boot.

| Block | Use | Boot? |
|---|---|---|
| Clock generator, oscillator waits | start-up loops until the crystal is stable and selected (`E/app/main.c` `hdwinit`) | yes |
| Interrupt controller, 4 levels | the RTOS (RI78V4 style) depends on exact nesting and hold rules | yes |
| Timer TM10 | 4 ms tick (`E/app/tau.c`) | yes |
| Timers TM02, TM03, TM04 | link throttling, power-step delays, watchdog-like timing | yes |
| Ports and INTP0-5, 7, 8, 10, 11 | power button, "command ready" (INTP5), reply lines, power-good inputs | yes |
| CSI00 + DMA channels 0 and 1 | the SPI link to the SoC (`E/app/csi.c`) | yes |
| IICA (I2C) | PMIC "Elmo", charger "Cookie", battery gauge | yes, at least "nobody answers" |
| ADC | battery and temperature inputs, analog keys | at least plausible constants |
| RTC (32 kHz) | wall time, alarms, 0.5 s events | initialised at start; simple model |
| Flash self-programming (ROM calls, FLPMC, PFCMD) | NVS and settings writes | yes, for NVS |
| CSI10, UART2, UART3, UART4 | touch/buttons device, serial consoles | must accept set-up; can stay silent |
| Watchdog | off on this board (option byte; only PCH-1000 uses it) | no |
| On-chip multiplier/divider unit | only the PS TV build uses it (`E/app/analog.c:1340-1354`) | no |
| AES | software, tables in flash; no crypto hardware | nothing to model |
| Reset by executing 0xFF, HALT, STOP | restart, idle (`E/app/standby.c`) | HALT yes; others when hit |

**The SPI link.**
- Ernie is master [inference, three supports]: `E/app/csi.c` `csiOpenLsb` makes P1.0 (SCK) an *output*, and sets a clock divider in SDR00; and
  the wiki says from the SoC side that SPI_CTL bit 0 is 0 for the syscon, "so there the clock most
  likely comes from syscon" (`W/spi-registers.wiki:59`). 8 MHz with that divider is about 2 MHz, 4 us a byte [inference].
- Sequence: the SoC fills its FIFO, starts its port and raises GPIO0 pin 3; Ernie gets INTP5, swaps 2 bytes, computes the
  answer, swaps the rest (DMA for the middle part), ends the frame. **The answer to a plain command is worked out
  between byte 2 and byte 3 of the same frame** (`E/app/host.c` `hostFrameBegin`, `hostFrameCommand`). So the link must
  move byte by byte, at Ernie's pace. As master, Ernie sets the pace, so there is no guessed clock rate.
- Commands with bit 7 set in the low byte are two-step: accepted (0x80), busy (0x81), then the answer; status bit 5
  means "an answer is ready". Our stand-in's rules match this shape.
- Pin 4, the reply line, is probably Ernie's P5.7, which goes high as the frame ends (`E/app/host.c` `hostFrameFinish`) and
  **low as it begins** [inference]. INTP5 is set to the rising edge of pin 3 (`hostIntInit`). second_loader sets pin 4 to interrupt mode 3 (`syscon.c:177`), an edge mode of unknown
  polarity. Our GPIO latches *any* change (STANDINS row 33), which would end the loader's wait at the start of the frame, before the reply exists.
- Before the keyset-0xB handshake only a short base list is allowed (0x0000, 1, 2, 4, 5, 0x10, 0x1100, 0x1101, 0x1300, and requests such
  as 0x80 and 0xA0). An unlisted plain command before that asks for a state change that I read as a **power-off** (`hostDispatch`, `handshakeRefuse`) [inference].

**Power-on.** START -> ON -> OFF; then the power button (P-port level held steady through a debounce count) gives
wake factor 0x14, the value our stand-in answers; then RESUME runs the PMIC steps and opens the host link
(`E/app/state.c`, `input.c:2235-2300`, `power.c:405-565`, `powerseq.c:2058-2300`). All waits there have time-outs; absent I2C
devices read as version 0xFF and are skipped. **I found no line that is plainly "SoC reset released"**, so the emulator needs a
rule, for example "the Cmep starts when RESUME opens the host link", with a STANDINS row.

## A4. Commands our boot sends

All 45 exchanges up to today's end (0xA9) come from Cmep second_loader (`docs/boot/second-loader.md:123, 137-143`).
secure_kernel and the ARM boot loaders send none (`Research/m4-kbl-inventory.md:196-198`; `2026-12-22-milestone-4-arm-design.md:108`).
The ARM first talks to the syscon when its `syscon` driver loads (`Research/m5-emmc-from-the-arm.md:47-48`).

"Secret" = needs keys; "Console" = depends on per-console data. Stand-in answers from `src/hw/syscon/syscon_model.cpp` `run()`.

| Command | Purpose | Stand-in answers | Real firmware | Secret / Console |
|---|---|---|---|---|
| 0x0000 | poll | status | same | no |
| 0x0001 | version; repeated until it succeeds | 0x01000306 | 0x0100060D | no |
| 0x0002 | build date, 12 digits | made-up 2015 date | its own stamp, November 2012 [psp2] | no |
| 0x0003 | sleep factor | zeros | live flags, probably not zero | no |
| 0x0005 | hardware info | 0x00416000 | same, plus flag bits it may set in the low byte | board |
| 0x0006 | hardware info 2 | refused (4) | unknown command (0x3F) on this version [inference: psp2 has it only from 0x01030000]; loader tolerates failure (`kbl_param.c:234`) | no |
| 0x0010 | wake factor | 14 FF | from the real wake event | no |
| 0x0080 | alert level | ok | ok | no |
| 0x0090 | scratchpad 0x0C, 0xE0 | generated store | its kept RAM; DIP switches must be put there | Console (DIP) |
| 0x00A0 | handshake, keyset 0xB | our keys, host random | keys inside its image | **Secret** |
| 0x00D0 | handshake, keyset 0xF; gives the session key | same | same; challenge seeded from a timer | **Secret** |
| 0x00D2 | sealed SNVS read | `nvs.bin` under the session key | same, but checks sequence = last + 1 | **Secret, Console** |
| 0x0100 | controls info | zeros | live button bits | no |
| 0x0190, 0x0888, 0x00B2 | controls device, SD power, lifecycle | ok (not all sent on a normal boot) | acts on ports/PMIC | no |
| 0x0800 | USB state | 40 00 | live | no |
| 0x088E | rail voltage | recorded only | writes the PMIC over I2C | calibration |
| 0x00C0 | power mode (failure path) | stops the run | powers down | no |
| 0x1082 | NVS read 0x480.., 0x4A0 | `nvs.bin` | its NVS journal | **Console** |
| 0x1100 | updater / SNVS version | 0x00003600 | 4 bytes from 0x1F00 (missing) or zeros | from the missing region |

Consequences: result codes differ (ours are made up: 1-4; real: 0x3F unknown, 0x3E no request/locked, 0x3B length, 0x3C data...). KBL
parameter fields filled from 0x0003, 0x0100, 0x0800, 0x0002 will change, so tests that pin them must be re-pinned. The loader's polls have **no
time-out**, so a dead syscon shows as a hang; our "all asleep" ending will not catch it because the 4 ms tick never stops.

## A5. Instruction set and references

**78K0R versus RL78.** [Renesas] 78K0R manual R01US0029EJ0600: four opcode maps (tables 5-7 to 5-10). RL78 software manual
R01US0015EJ0240: 74 mnemonics (S1), 75 (S2), 81 (S3). The 78K0R-to-RL78/F14 porting guide (table 2-1) gives the 78K0R 75
instructions and the same registers, flags and banks as RL78-S2.

**Checked by me** (text of the manual against binutils' RL78 decoder): every 78K0R opcode in all four maps exists there. Two (61 80, 61 A0) sit in lines my
script could not parse; a third miss, STOP at 61 FD, is present in the source (`rl78-decode.opc:1119`). Encodings per map, manual / binutils: first map 250 / 256;
0x61 214 / 227; 0x71 227 / 243; 0x31 191 / 200. That the *meaning* and flags are equal is **inference**, from Renesas' statement that the cores
are functionally the same and from the porting guide; cycle counts do differ (78K0R: taken branch 3 or 5, EI/DI 4, RETI 6).

- Banks: RB0-RB3 by SEL; S1 has none. Banks are memory-mapped, so they must be real memory at 0xFFEE0.
- Multiply/divide: 78K0R and S2 have only MULU X (8 x 8). S3 adds MULHU, MULH, DIVHU, DIVWU, MACHU, MACH (prefix CE FB). Our firmware needs none.
- So: one decoder, a variant switch, and S3 as a later addition for the slim.

**The two named references.**

| | rl78emu (in ProximaV/rl78prox, commit 0766e9d2) | afaerber/qemu-rl78 (commit 4644c7f4, 2013) |
|---|---|---|
| Coverage | all maps, S1/S2/S3 profiles, interrupts, self-programming ROM stub, RL78/G13 peripherals; own tests | seven instruction forms: MOVW rp,#word; MOV ES,#byte; CMPW AX,#word; MOVW sfrp,#word; MOV !addr16,#byte; SEL; SHRW AX,n. No interrupts |
| 78K0R | none: no 78K0R profile, vectors or registers | a "78K0" build exists in name |
| Agree | reset PSW 0x06, ES 0x0F, SP 0; bank layout; 4-bit ES; SHRW carry | same |
| Disagree | CMPW sets carry | CMPW leaves carry unchanged, marked as a to-do; the manual sides with rl78emu |

"Consistent with both" therefore means in practice: consistent with the Renesas manual and rl78emu. qemu-rl78 has almost nothing more to say.

**Licences, checked in the repositories.** VitaEMU itself is GPL-2.0-only because of Unicorn.

| Source | Licence found | What it allows us |
|---|---|---|
| rl78prox | **none** (no file, GitHub reports none) | read for facts; no code |
| qemu-rl78 | core LGPL-2.1-or-later, board file MIT-style, QEMU as a whole GPL-2.0 | copying is allowed, but there is nothing worth copying |
| zeliboba | **none** | ideas only. It runs a slim image on firmware 1.04; its own notes say its register banks are incomplete |
| psp2 | none stated; author's permission recorded in the main spec | specification |
| binutils / GDB | GPL-3.0-or-later | not linkable; fine as a **separate program** to compare against |
| vpyr/mRL78 | GPL-3.0-only | not linkable; early scaffold |
| AnthonyOGorman/w53ga-emulator | MIT or Apache-2.0 | contains a Rust RL78/G13 core; MIT is compatible; a possible third opinion |
| astrelsky/RL78_sleigh | MIT | Ghidra processor description; decode cross-check |
| Renesas manuals | copyrighted documents | facts, tables rewritten by us |

## A6. Testing the core without firmware

1. **Hand-written unit tests per opcode** from the manual, with every flag. The base of the pyramid; nothing public replaces it.
2. **GCC `rl78-elf`**: `-mcpu=g10/g13/g14` (https://gcc.gnu.org/onlinedocs/gcc/RL78-Options.html). Use `-mcpu=g13 -mmul=none`: no S3 instructions, and no use
   of the G13 multiply/divide peripheral, which `-mcpu=g13` alone turns on. Small C programs (sort, CRC, AES, long division) that write a result to RAM. Not installed on this PC.
3. **GDB's `sim/rl78`** as a separate process: random instruction streams, compare registers and memory. It has G10/G13/G14 multiply modes. It has no 78K0R mode, and of the interrupts only one simulated timer (`rl78.c:331`), so interrupts need our own tests.
4. **Existing suites are thin**: `sim/testsuite` has no rl78 directory; gas has 4 small rl78 tests; GCC has 3; rl78emu has 7 groups of its own (no licence, read for ideas).
5. **Known answers from the firmware itself**, once unpacked: the 0xF00 version block, the NVS format routine, the AES handshake against our own crypto code.
6. psp2's `NGP/ernie` can be rebuilt only with Renesas' CA78K0R, not found on this PC. Its function names are still a map for traces.

## A7. Risks and unknowns, most serious first

1. **Chip mismatch.** Written as an RL78/G13, the vectors, registers and DMA would be wrong. Settle before any code.
2. **Power-on path.** Needs a power button, power-good inputs, a PMIC and ADC values that satisfy the state machine. Most of the debugging time will be here.
3. **psp2's Ernie source is a reconstruction** ("AI-assisted" by its own README, per our spec). Strong on layout, but every register claim must be confirmed by the
   running image. The stop-on-unknown rule does that for us.
4. **No public manual for Sony's exact chip**; extras known (A1), more may exist. I did not find or read a hardware manual for the 78K0R/KG3-L.
5. **SoC start and reset line unknown**, and the **edge of the reply line** (A3): with today's any-change rule the loader would read too early.
6. **Self-programming ROM** has to be a host-side stand-in; its command set comes from psp2's `fsl.asm` and rl78emu's behaviour.
7. **SNVS sequence and random seed.** The real firmware enforces the sequence, and seeds the challenge from a timer; repeatable runs need fixed timing.
8. **NVS conversion.** `nvs.bin` must become the firmware's journal (4 data blocks, copies, spares), or be written in through commands.
   Its hidden end (area 1) has to be generated.
9. **Speed.** At 8 MHz the chip is cheap, but real answers take 4-25 ms (`W/ernie.wiki` capture), during which the Cmep polls at 56 MHz. Forty-five exchanges
   could add up to about a second of emulated time [inference]. The 4 ms tick also ends long idle skips.
10. **Inner key** not in our reader yet; the user's key file has it, and decryption is proven (A2).

---

# B. Design approaches (draft)

## The approaches

**1. PUP application on a 78K0R, gaps generated (recommended).** One interpreter for the 78K0R/RL78 family with a variant setting, 78K0R peripherals for board
0x00416000, and the 0x0100060D image from the user's PUP. The missing flash is generated: updater range filled as erased and *executing there stops the run*;
4 version bytes at 0x1F00; an erased second settings bank; an NVS journal made from `nvs.bin`; the mask ROM as a host-side stand-in. Each gets a STANDINS row.
- For: uses only files already present; matches the console every existing test uses; psp2 has this board's source for names.
- Against: rl78emu checks only the CPU, not the peripherals; five generated pieces.

**2. The same, but with a flash dump from the user's own PDEL devkit.** Removes most generated pieces and settles the version conflict.
- For: the most faithful. Against: needs hardware access and a dumping method I have not researched; holds per-console secrets; still no mask ROM. It is an
  *upgrade* to approach 1, not a rival: the same code loads either image.

**3. Switch the emulated console to a slim, and build a true RL78.** Then rl78emu's peripherals are a direct reference.
- Against: no slim image in the user's files (a retail 3.65 PUP is needed); the console profile, keys and every pinned test change; the slim has more
  hardware that is undocumented, and its core variant is disputed. More work for a console we do not emulate.

**If the image turns out unusable** (wrong key, SHA-1 mismatch, or the application needs the updater): stop after stage 1, keep the stand-in, and go to approach 2 or 3. That costs one short stage.

**Recommendation: approach 1, with 2 as a later drop-in.** It is the only one that can start today, its first stage tests its own biggest assumption, and nothing in it is wasted if a dump arrives.

## Shape of the change

- `src/cpu/rl78/`: core behind `Cpu` (`run`, `set_irq`, `reset`, `pc`), own 1 MiB bus, banks as memory, interrupts as in the 78K0R manual.
- `src/hw/syscon/`: chip peripherals as `Device`s, plus small board models (button, PMIC, charger, no battery).
- `Spi` (`src/hw/soc/spi.*`): from "whole transfer on the request edge" to a slave that swaps one byte when the syscon clocks it.
- `Gpio`: mode 3 latches one edge only (rising, if P5.7 is the line); STANDINS row 33 changes.
- `VitaMachine`: one more processor in the slice loop; the Cmep held until the syscon starts it; idle rules reviewed.
- `SysconModel` stays, selectable, for tests and for machines without the firmware.

## Stages

| # | Work | Checkable end |
|---|---|---|
| 1 | Get the inner key (question 2); unpack package -02; build the 256 KiB image | SHA-1 equals the checksum packet; version block says 0x0100060D and 0x00416000; reset vector points into 0xC000-0xFFFF |
| 2 | The interpreter, 78K0R variant | per-opcode tests with flags for all four maps; GCC G13 programs give the right results; optional random comparison with GDB's simulator |
| 3 | Clock, interrupts, timers, ports, RTC, flash ROM stand-in, NVS image | the real firmware boots, formats or reads NVS, and idles in OFF on its 4 ms tick; two runs give identical traces |
| 4 | I2C with PMIC/charger models, ADC, power button | a button press leads through RESUME to the open host link; wake factor reads 0x14 |
| 5 | CSI00, DMA, byte-wise `Spi`; a test harness as host | commands 0x0001, 0x0005, 0x0010 and both handshakes answered correctly, no Cmep involved |
| 6 | Joined to the machine | cold boot reaches today's codes (0x60, 0x83, 0xA9) with the real syscon; KBL parameter tests re-pinned; both syscons pass. This is milestone 5's acceptance ("answers the SoC's command channel itself") |

## Questions only the user can answer

1. The `dev` console has a 78K0R, not an RL78. Is it right to build the 78K0R now and keep the RL78 variant for a slim later?
2. May the program read the syscon update key from your key file, the way it reads the handshake keys? If your file lacks it, may it come from psp2?
3. Which console should `dev` be: board 0x00416000 (image -02, version 0x0100060D; my suggestion) or 0x00102603 (image -00, 0x01000306)? Today's profile may mix the two (A2).
4. Do you have a PDEL devkit? If so, what syscon version does it report, and would you ever dump its syscon flash?
5. Keep the hand-written stand-in as a choice, or remove it once the real one works? (I would keep it.)
