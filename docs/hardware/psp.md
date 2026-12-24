# The PSP side

The PSP that sits in the Vita's SoC: an Allegrex, its memories, the Graphics Engine, KIRK and an LCD controller whose picture the ARM collects. Wanted parts and sources are in `docs/superpowers/specs/2026-12-23-allegrex-design.md`; this file is what the code has become. Code: `src/cpu/allegrex`, `src/hw/psp`.

| Where | What |
|---|---|
| `Kermit` | the whole side: both buses, the core's turns, the 32 lines to and from the ARM, reset and hold |
| `PspSysreg`, `PspInterrupts`, `PspTimers`, `PspSystemTime` | the system block |
| `PspLcdc`, `PspLineTimer`, `LcdDma` | the picture's way out |
| `Ge`, `Kirk` | graphics, crypto |
| `PspBench` | runs our own programs, without a kernel (`vitaemu-psp`) |
| `PspBoot` | runs Sony's boot ROM, boot loader and kernel from the user's files, and plays the ARM as far as they need one |

The console has the side too, in reset, as the firmware leaves it until a PSP title starts.

## Sony's kernel on the bench

It needs the firmware's `compat_sm.elf`, `pcbc.elf` and `pcff.elf` and the KIRK keys of the PSP, which `KeyStore` reads by name from the user's key files (`keys_psp.py` beside the others). Without them the boot ROM's first command, KIRK 1, stops the run and names the key.

With 3.65 the handshake is through and the kernel's modules have started when, at 158 ms of the machine's time, the first call goes to the ARM: pipe 0, mode 9, command `0x41C`. No service is behind it, so the kernel sleeps from there on. The test `psp_kernel_drivers` answers each call with 0, which is no service either, but leads on through the drivers: 35 calls, the last at 414 ms. All 42 modules are in memory then. `sceInit` has nothing to start, because the ARM names no title, and ends in a loop at 325 ms.

What the kernel taught, against the first version and the design:

- `mfic` and `mtic` are the lowest bit of Status. There is no second switch.
- `jr` and `jalr` ignore the two lowest bits of the address. The interrupt manager keeps flags there.
- `0xBC100000` + 0x00 has the causes of an NMI, and ones written to +0x04 clear them.
- The system time at `0xBC600000` asks with interrupt **19**: of 15 to 19, the kernel enables only that one for it.
- `0xBE740000` is a peripheral timer that counts the LCD controller's lines (clock select 7 in `0xBC100060`, bits 4 to 6) and keeps the count at each vertical sync.
- KIRK 1's layout is right: header and data of the boot loader pass both checks.

## KIRK's commands

| Command | What | In the kernel of 3.65 | Keys |
|---|---|---|---|
| 1 | opens a block that brings its own keys | boot ROM, boot loader, `memlmd`, `mesg_led` | `KIRK1_KEY`; signed: `KIRK1_PUBLIC`, `KIRK1_CURVE_*` |
| 2 | opens such a block and writes it again, bound to this console | `mesg_led` | `KIRK2_KEY`, **which the user's files do not have**; this console's |
| 3 | opens what 2 wrote | `mesg_led` | this console's; signed: `KIRK3_PUBLIC`, `KIRK1_CURVE_*` |
| 4, 7 | AES-128-CBC with a key of the engine's | `openpsid`, `mesg_led`, `amctrl`, `memlmd` | `KIRK7_KEY_xx` |
| 5, 8 | the same with a key of this console's | `openpsid` (5), `amctrl`, `memlmd` (8) | this console's |
| 6, 9 | the same with a part of the user's | nobody | **a stop: the input is not known** |
| 10 | checks the header of a block for 1, 2 or 3 | nobody | as the block's; signed: `KIRK2_PUBLIC` for 2 |
| 11 | SHA-1 | all of them | - |
| 12, 13 | a key pair; a number times a point | `openpsid` | `KIRK_CURVE_*` |
| 14, 15 | random numbers; makes them ready | `openpsid`, `mesg_led`, `amctrl`; `memlmd` | - |
| 16 | signs a hash with a private number that is wrapped for this console | `openpsid` | this console's, `KIRK_CURVE_*` |
| 17 | checks such a signature | `openpsid`, `mesg_led`, `memlmd` | `KIRK_CURVE_*` |
| 18 | checks a certificate from the id storage | `openpsid` | this console's |

The third column comes from the loaded modules themselves: every call of `memlmd`'s four functions, with its number. `openpsid` has `chkreg`, `memab` and `ddrdb` in it.

A block is a header of 0x90 bytes, a gap and the data. At 0x00 are the wrapped keys, then CMACs at 0x20 and 0x30 or signatures at 0x10 and 0x38; the first covers 0x60 to 0x8F, the second 0x60 to the end. 0x60 is the mode (1, 2, 3), 0x64 bit 0 says "signed", 0x70 the size, 0x74 the gap. Command 2 answers with the same, mode 3. `mesg_led` keeps only the first 0x40 bytes and the data, and builds a header with mode 3 for command 3 itself; so the codes have to be made over that mode.

An error leaves the output alone. Results: 2 mode, 3 header, 4 data, 5 signature or certificate, 0xD no such command, 0xE key code, 0xF size, 0x10 no data.

**What is not made.** A signed block for command 2 stops the run: the answer would need a private key of Sony's. The certificate is 0xB8 bytes: an id, a public point, Sony's signature over both (0x38), Sony's point, the wrapped private number (0x88), and a code (0xA8). Command 18 checks only the code, with a key of the console (as the Vita's own service does, STANDINS 306), so on a console of ours it says who sealed the certificate, not whether Sony signed it. We make none, and 18 answers 5. Then:

- `sceChkreg`'s console code and flags, `sceOpenPSID` and the calls that authenticate two consoles to each other (`memab`) return an error.
- At start only the disc driver (`np9660`) asks, through `npdrm`: it wants the console's id, gets the error and has no disc image. Titles from the store need that id.
- Command 16 has nothing to sign with, as the private number would come from the certificate.

## Registers added for it

| Address | What |
|---|---|
| `0xBC600000` | the time; +4 what it is compared with; +8, +0xC divide and multiply 48 MHz; +0x10 a mode, 0. The interrupt stays until +4 is written |
| `0xBC10003C` | two "timer event" signals, kept |
| `0xBC100048` | a semaphore between this processor, which writes 1, and the Media Engine, 2: the first has it until a 0 is written. The kernel takes it around video conversion, whose next step is a call to the ARM |
| `0xBC100068` | the PLL: bits 0 to 3 a setting, bit 7 starts a change. See below |
| `0xBC100090`, `0xBC100094` | the chip's serial number, 64 bits: made up for each console, like the key of KIRK 5 and 8 (`docs/STANDINS.md`, 298). The kernel's licence and PSID modules read it |
| `0xBC100098` | fuses with voltage corrections: 0 |
| `0xBE740000` | mode; +4 count; +8 count at the last sync; +0xC limit; +0x10, +0x14 compared with; +0x20 busy, 0; +0x24 go. Any use but the display driver's stops the run |

| `0xBD000034`, `0xBD000040`, `0xBD000044` | the memory controller's part of a change of the PLL, below |

### A change of the clock

A game asks `scePower` for a clock (`scePowerSetClockFrequency`: PLL, core, bus). The power driver looks up the PLL's setting in a table, and if it is not the present one it tells the other drivers, waits for the display, and has `lowio` change it by code that runs in the SRAM, as the memory cannot be used meanwhile: the wait states at `0xBD000030`, `+34` and `+44`, the setting with bit 7 at `0xBC100068`, and then a delay at `0xBD000040`, with looks for bit 8 there to come and go. The looks end after 350 without it, and nobody checks. Then the dividers.

| Setting | 0 | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|---|
| MHz (with bit 3: half) | 37 | 148 | 190.3 | 222 | 266.4 | 333 |
| of 333 | 1/9 | 4/9 | 4/7 | 2/3 | 4/5 | 1 |

The kernel takes what it reads there for the truth: with 0 after a reset it believed in 37 MHz, so a wish for 222 MHz always meant a change of the PLL, and that stopped the run at `0xBD000044`, which was not there. The setting after a reset is 5, as the core does run at 333 MHz (`docs/STANDINS.md`, 336 to 338). The test `psp_kernel_clocks` has the kernel of 3.65 change the clock six times: what it says afterwards is the clock the core runs at.

### Not modelled, and a stop

All 143 modules of `pcff` were searched for device addresses; 142 could be read (the one at offset `0x53ee00` is packed in another way). What this machine does not have, and what uses it:

| Address | Who | When |
|---|---|---|
| `0xBE780000`, timer 2 of the peripheral timers | the display driver | never. Its export `0xE97E9718` sets up a second vertical blank between two (clock select 4 in bits 8 to 10 of `0xBC100060`, mode `0x8A4`, the time in +0x10, interrupt 50, which +0x18 reports and +0x1C takes back). No module imports that number, and the function wants a flag that the module clears at its start and never sets. What clock 4 is and what the mode's bits say is not known |
| `0xBE700000`, timer 0 | `lowio` | for the interlaced pictures of a television, in the display modes with the scaler, which are a stop themselves |
| `0xBCC00000` | the Media Engine's own start code | never: this chip has no Media Engine; the ARM decodes |
| `0xBC400000`, the profiler | the thread manager | at a change to or from a thread that has an area for its profile |
| `0xBE340000`, `0xBE540000` | the infrared driver | when a program loads it; the Vita has no such port |
| `0xBC100044`, `+80`, `+B0`, `+E8`, `+100`, `0xBC000050` | `lowio`, for exports no module imports, and for the television's modes | never here |

## What polling costs

A loop of four instructions that reads a register, in host cycles an instruction (a loop over memory: 28 to 43): most registers 54 to 58, the time and the timers 63 to 67, the display's line and the line timer 65. Until 2026-12-24 a timer's control word with its interrupt on cost 369, because each look made a new event and ended the core's turn, and the line 126, because of a map. A turn that is not cut up is rounded less often: such a loop now runs 33,633,011 instructions in 101 ms instead of 33,633,041 (exact: 33,633,000). Nothing else counts differently.

## The ARM's end in the console

`compat.skprx` (3.65) touches three pages itself and asks the secure world for the rest:

| Address | What the driver does there |
|---|---|
| `0xE5070000` | the lines: writes ones to let line n through and to raise it, and reads both back |
| `0xE5071000` | the LCD DMA: sets it up at a start, and stops it before the console sleeps |
| `0xE8100000` | the shared SRAM: three mailboxes for calls, their returns, fifteen for its own interrupts, the controls |
| monitor call `0x11D` | a bank's word at `0xE8300120` + 4n |
| monitor call `0x11E` | power on, start and stop: pervasive's words (`pervasive.md`) with the ports stopped at `0xE8301200` and `0xE8301204` |
| `compat_sm`, on the security processor | the boot program into the SRAM, with its access word at `0xE8000004` |

ARM interrupts 68 to 70 are calls, 71 to 73 say that a return was taken, 74 asks for the display's line, which the driver reads from the panel's DSI (`0xE505004C`); 65 and 78 are the debugger's. Sound has no path of its own: it goes as calls, and the ARM's application plays it.

On the way down the driver stops the PSP's ports and empties the banks while the core still runs. A core whose port is stopped waits, so it never meets the empty banks; no picture is taken meanwhile either.

The unmodified driver loads and starts in every run of the console and enables its seven interrupts. The rest needs a PSP title with its licence: the application (`NPXS10028`) waits for one before its first call of the driver, `compat_sm` asks which kind of console it is on, and the driver wants the account's activation and the title's licence. None of that is made up here, so no run of the firmware lets the PSP's core go. `vita_machine_psp_driver` does what the driver does, register by register and twice over, with programs of our own on both sides.
