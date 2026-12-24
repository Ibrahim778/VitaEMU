# The display: IFTU, DSI and the panel

A picture goes from memory through an **IFTU**, which fetches, scales and converts it, and a
**DSI** head, which gives it its timing, to the panel. Sources: the henkaku wiki's pages on
the IFTU and DSI registers, and runs of the 3.65 firmware.

## IFTU

`0xE5020000` feeds the built-in panel, `0xE5030000` HDMI; each has two planes, at `+0x0000`
and `+0x1000`, and what puts them together at `+0x2000`. `0xE5040000` is the converter: it
writes to memory again. Interrupts: 204 and 205, 206 and 207, 255.

A plane:

| Offset | |
|---|---|
| `0x04` | read: bit 1 the bank being shown, bits 0 and 8 a picture is on its way |
| `0x40`, `0x50` | status, interrupts on. Bit 0: a picture has begun |
| `0x80`-`0x88` | background, three components of 10 bits |
| `0x8C` | alpha for the whole plane, 0-255 |
| `0xA0` | bit 0: use each pixel's own alpha instead |
| `0x104`-`0x12C` | the matrix for a source of Y, Cb and Cr: what is taken off Y, and off Cb and Cr, then nine coefficients of 12 bits, 512 is 1 |
| `0x130`-`0x168` | the matrix for a source of red, green and blue: what is added, nine coefficients, limits |
| `0x100` | bit 0 turns conversion on by the driver's account; it is 0 where the camera has Y, Cb and Cr made into RGB, and has no effect here |
| `0x180` | bit 0: smooth when scaled |
| `0x200`, `0x300` | two banks, of which the next picture takes the one chosen at `+0x2010` or `+0x2018` |

A bank has the addresses of up to three planes of memory (`0x00`), format, width and height
(`0x40`-`0x48`), "off" (`0x4C` bit 0), what lies between rows (`0x54`, `0x58`), how much is cut
off each side (`0x60`-`0x6C`), the same for what comes out (`0x80`, `0xA0`-`0xB8`), the step
from pixel to pixel in 16.16 (`0xC0`, `0xC4`) and where it goes on the background (`0xC8`,
`0xCC`).

Formats: `0x1`-`0x80` packed RGB of 16 and 32 bits, `0x100` three planes of RGB, `0x1000`-`0x8000`
packed YCbCr, `0x10000`, `0x20000` and `0x200000` in planes. A matrix is used
only between a format of RGB and one of YCbCr (`STANDINS.md`, 233).

Format `0x80020000` is macroblock by macroblock, as Venezia's codecs have their pictures: 256 bytes of
luma for each, and in the second plane 64 of Cb and 64 of Cr (`STANDINS.md`, 190).

Format `0x80140000` is a picture in the VIP's work memory, seen by columns ([vip.md](vip.md)); its first
pixel is at the lowest address for the VIP's cores, which is the last byte of 8 here.

At `+0x2000`: bit 0 of the first word switches the head on, bit 0 of `+0x04` blends, and
`+0x20` says how (`STANDINS.md`, 99). For plane B over plane A, with alpha *a*:

| `+0x20` | Result | Who |
|---|---|---|
| 4 | B·a + A·(1-a) | the boot logo, which raises *a* step by step |
| 2 | B + A·(1-a) | the shell's layer |

## DSI

Head 0 at `0xE5050000` (interrupt 213) is the panel's, head 1 at `0xE5060000` (210) HDMI's, with a
clock of its own ([hdmi.md](hdmi.md)).

| Offset | |
|---|---|
| `0x000` | control: 0 stops, 1-4 start |
| `0x008`, `0x00C` | clocks in a line, lines in a picture |
| `0x01C` | first and last line that show |
| `0x040` | the line at which the IFTU begins to fetch |
| `0x04C` | where it is: line, column, and bit 31 while it shows |
| `0x050`, `0x054` | status, interrupts on |
| `0x05C`, `0x060`, `0x06C` | three places in the picture that set bits 1, 2 and 3 of the status |
| `0x500`-`0x51C` | programs for the link |

The events come at their places in simulated time, for the panel 59.9 pictures a second
(`STANDINS.md`, 98).

## The panel

An OLED panel by its command side: SPI controller 2, units of nine bits, the first of them 0
for a command and 1 for a parameter. It shows what comes over DSI once it is awake (`0x11`)
and on (`0x29`). GPIO 0 pin 0 is its reset. What sets brightness or colour is taken and
changes nothing; an unknown command stops the run.

`vitaemu run --picture FILE` writes what the panel shows at the end of a run, `--window` shows it.

## OLED or LCD

The later handhelds have an LCD. VitaEMU has none, because no console it can be has one. This is
how the firmware chooses, read in the 3.65 development kit's own modules.

`psp2bootconfig` loads one of the two drivers, before any of them has seen a panel: `lcd` when bit
0 or bit 3 of the first byte of the **second hardware info** is set, `oled` otherwise. No other module in `os0` names
either file, `lcd` does not start beside `oled`, and `oled` without its panel does not hand over
to `lcd`. No DIP switch takes part. The second hardware info is 16 bytes that second_loader asks
the syscon for (command `0x0006`) and leaves in the KBL parameters at `+0xE8`; when the syscon refuses, they are 0.

So the panel is a property of the syscon's firmware, and that belongs to a board:

- The 3.65 update for development kits has syscon firmware for `0x00102603`, `0x00415200`,
  `0x00416000` (the board VitaEMU is) and `0x00601000`. In all four, command 6 is missing from the
  table of commands, and bit 5 of the hardware info ("there is a second") is clear. The first
  three, run here, answer it with `0x3F`, no such command; the last writes a register (`0xFFFAB`)
  that our board does not have, and stops. `ernie_real_no_lcd_board` shows it.
- The boards with an LCD are USS-1001 and USS-1002 (hardware info `0x0080xxxx` and
  `0x0082xxxx`). The kit's update has no firmware for them, so the flash of such a syscon could
  not be filled.

An answer to command 6 that the board's firmware does not give would bring up the LCD driver, and
be a console that does not exist. What a real one needs first:

| | Fat consoles and kits | USS boards |
|---|---|---|
| Syscon | 78K0R/Kx3, 256 KiB of flash | RL78/G13, 384 KiB: other instructions, timers, serial units, pins; its firmware from an update for these boards |
| Power | the chips in [board-power.md](board-power.md) | another power controller (MB44C032, by the wiki) |
| Motion | the sensor board's own processor | USS-1002: none, the ARM reads the sensors itself |
| Connector | multi connector | micro-USB: other syscon commands for what is plugged in, and other settings of the USB port |
| Also different by the board number | | speed of I2C, memory card's voltage, LEDs, codec's settings, Bluetooth, remote control |

What the LCD itself would be, for whoever gets that far. The driver also uses SPI controller 2 with nine
bits, but there are two reset pins, GPIO 0 pin 0 and GPIO 1 pin 7. The answer to `0xA1` has 0 for the supplier, then a revision that picks one
of three scripts (below `0x25`, below `0x32`, above), then `0xFF`. The commands are `0x0A`,
`0x10`, `0x11`, `0x28`, `0x29`, `0xA1` and, between two `0xB0`, `0xB8`, `0xBB`, `0xC0` and `0xC9`. The
backlight is a chip at `0xC8` on I2C bus 1, not the PWM block: register 5 is the level, raised in steps of
64 every 16 ms, register 14 switches it on. DSI has 1120 clocks in a line and 585 lines, where the OLED has 1050 and 594 (the wiki).

Tested by `picture_formats`, `iftu_planes`, `iftu_converts`, `dsi_timing`, `oled_panel_commands`
`png_layout` and `ernie_real_no_lcd_board`.
