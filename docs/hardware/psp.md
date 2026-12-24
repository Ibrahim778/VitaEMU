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

With 3.65 the handshake is through and the kernel's modules have started when, at 158 ms of the machine's time, the first call goes to the ARM: pipe 0, mode 9, command `0x41C`. No service is behind it, so the kernel sleeps from there on. The test `psp_kernel_drivers` answers each call with 0, which is no service either, but leads on through the drivers: 19 calls, until at 271 ms the kernel has a certificate checked with KIRK 18, which is not modelled.

What the kernel taught, against the first version and the design:

- `mfic` and `mtic` are the lowest bit of Status. There is no second switch.
- `jr` and `jalr` ignore the two lowest bits of the address. The interrupt manager keeps flags there.
- `0xBC100000` + 0x00 has the causes of an NMI, and ones written to +0x04 clear them.
- The system time at `0xBC600000` asks with interrupt **19**: of 15 to 19, the kernel enables only that one for it.
- `0xBE740000` is a peripheral timer that counts the LCD controller's lines (clock select 7 in `0xBC100060`, bits 4 to 6) and keeps the count at each vertical sync.
- KIRK 1's layout is right: header and data of the boot loader pass both checks.

## Registers added for it

| Address | What |
|---|---|
| `0xBC600000` | the time; +4 what it is compared with; +8, +0xC divide and multiply 48 MHz; +0x10 a mode, 0. The interrupt stays until +4 is written |
| `0xBC10003C` | two "timer event" signals, kept |
| `0xBC100090`, `0xBC100094` | the chip's serial number, 64 bits: made up for each console, like the key of KIRK 5 and 8 (`docs/STANDINS.md`, 298). The kernel's licence and PSID modules read it |
| `0xBC100098` | fuses with voltage corrections: 0 |
| `0xBE740000` | mode; +4 count; +8 count at the last sync; +0xC limit; +0x10, +0x14 compared with; +0x20 busy, 0; +0x24 go. Any use but the display driver's stops the run |

Not modelled, and a stop: KIRK 2, 3, 16 and 18, and the second peripheral timer at `0xBE780000`. Of the modules in memory after the drivers have started, only the display's has code for that timer (it would ask with interrupt 50, for a second vertical blank between two), and that code runs only while a flag is set that the module clears at its start and never sets. What its clock and its counts are is not known, so it stays a stop.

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
