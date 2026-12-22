# Pervasive

The SoC's block of clock, reset and gate registers, at `0xE3100000`. This page lists
what the boot code is known to use and how `src/hw/soc/pervasive.cpp` models it. Names
are the ones in psp2's register header where it has one.

Every register below is 32 bits and plain storage: it reads back what was written and
has no other effect in the emulator, except where noted. An offset that is not listed
does not exist: touching it stops the run, so a register nobody has looked at cannot
be mistaken for one that reads zero.

| Offset | Name | Use by the boot code |
|---|---|---|
| `0x0000` | revision | Read-only. Must be at least `0x42` in its low 24 bits; bit 31 selects how bits 29:28 give the DDR channel count; `0x30` and `0x32` skip a write to the eMMC engine. The emulator returns `0x00000042` |
| `0x0004` | cache status | Read-only. Bit 1 says the level 2 cache is defective; the ARM boot loader reads the word beside the revision and only prints a line if the bit is set. The emulator returns 0 unless the device is built with another value (`docs/STANDINS.md`, 54) |
| `0x0030`, `0x0050`, `0x0180` | unnamed | written during ARM start and early boot |
| `0x0044` | DDR isolation | DDR bring-up |
| `0x0124` | SDIF voltage | bit 0 set before the eMMC is used |
| `0x0194` | game card | cleared after an SNVS command |
| `0x1000` | reset: ARM | `0x0001000F` holds the cores in reset. A write is shown as the event `arm reset` |
| `0x10A0` | reset: SDIF 0 | 0 to release |
| `0x1100` | reset: GPIO | 0 to release |
| `0x1104` | reset: SPI 0 | 0 to release |
| `0x1120`-`0x113C` | reset: UART 0-7 | |
| `0x1160` | reset: DDR | |
| `0x1184` | unnamed | ARM clock sequence |
| `0x1190` | reset: Bigmac | pulsed (1, then 0) during the SDIF reset; no effect here |
| `0x2000` | gate: ARM | |
| `0x20A0` | gate: SDIF 0 | 1 to clock |
| `0x2100` | gate: GPIO | 1 to clock |
| `0x2104` | gate: SPI 0 | 1 to clock |
| `0x2120`-`0x213C` | gate: UART 0-7 | |
| `0x2160` | gate: DDR | |
| `0x2180` | unnamed | ARM clock sequence |
| `0x3000` | ARM clock | |
| `0x3040` | Cmep clock | The low digit selects the frequency the MeP timer counts at: 4 is 56 MHz, 6 is 111 MHz. Any other value stops the run |
| `0x3050` | bus clock | |
| `0x3090` | DRAM clock | |
| `0x5000`-`0x501C` | UART clock generators | |
| `0x10C00` | unnamed | ARM clock sequence |

Not modelled yet, because the loader reaches them only after the eMMC: the bus idle
handshake at `0x00C0` and the voltage read-backs at `0x4000`-`0x4014` and
`0x40A4`-`0x40AC`.

The ARM boot loader, before progress code `0x83`, uses only registers already in the
table, plus `0x0004`: the GPIO gate (`0x2100`: read, OR in 1, read back) and, for
each UART it starts, the reset word (`0x1120 + 4n`: set, later cleared and read
back), the gate (`0x2120 + 4n`: set, read back) and the clock generator
(`0x5000 + 4n` = `0x1001A`). Its source has seven UARTs (n = 0 to 6); the eighth word of
each kind in the table was there before and is kept. Tested by `pervasive_arm_side`.

The loader waits for most writes by reading the register back until it shows the
value written; there is no timeout, so storage is the least that lets it continue and
is what a working console shows.

## Registers with behaviour of their own (added for second_loader)

| Offset | Behaviour |
|---|---|
| `0x00C0` | reads 1 until 1 is written to it, then 0: a handshake in the ARM clock sequence |
| `0x1004`, `0x2004` | DSP reset and gate: storage |
| `0x4000`-`0x4014`, `0x40A4`-`0x40AC` | voltage calibration words, read-only. They read 0 here ("not calibrated") |
