# GPIO, I2C, SPI and the blocks that only keep settings

What the kernel's `lowio` module and the drivers above it use on the ARM's bus, as far as
VitaEMU has it. Offsets are from the henkaku wiki's pages and from runs of the 3.65
firmware. Every register that is not named here stops the run.

## GPIO

Port 0 at `0xE20A0000`, port 1 at `0xE0100000`; the ARM and the Cmep share both.

| Offset | | |
|---|---|---|
| `0x00` | direction | 1: output |
| `0x04`, `0x34` | levels | read |
| `0x08`, `0x0C` | set, clear | written |
| `0x14`, `0x18` | interrupt mode | two bits a pin: 2 a rising edge, 3 a falling one |
| `0x1C`-`0x2C` | five masks | 1: does not interrupt. All ones after a reset (`STANDINS.md`, 94) |
| `0x38`-`0x48` | five status words | ones clear |

Each status word with its mask is an interrupt of its own: 248-252 for port 0, 253, 254 and
49-51 for port 1. The kernel gives the five of a port falling priorities, `0x50` to `0xD0`, and lets every core take each:
a driver chooses the word by how urgent its pin is.

## I2C

Bus 0 at `0xE0500000` (interrupt 142), bus 1 at `0xE0510000` (143). Software puts bytes in a
FIFO of 64, then writes a command with a count above it; the controller makes start, address
and acknowledge.

| Offset | | |
|---|---|---|
| `0x00`, `0x04` | FIFO | in, out |
| `0x08`, `0x0C` | empty the FIFOs | |
| `0x10` | address | 7 bits |
| `0x14` | command | see below |
| `0x18` | speed | kept; the kernel writes 5, or 4 on later boards |
| `0x1C` | busy | 1 while a command is under way |
| `0x20`, `0x24` | bytes in the FIFOs; bytes moved | |
| `0x28`, `0x2C` | status, mask | 1 done, 2 nobody answered, 4 stopped, 8 started again |

Commands: `0x02` write, `0x0A` write on, `0x03` and `0x13` read, `0x0B` and `0x1B` read on,
`0x04` stop, `0x05` start again, `0x07` let go. On bus 0 are the audio codec (`audio.md`), the clock
generator and the camera at the back (`camera.md`), on bus 1 the camera at the front and the HDMI
transmitter (`hdmi.md`). What is not there does not acknowledge.

A byte takes 85 us with its acknowledge, a clock of 106 kHz, and the address is a byte too. This was measured on a dev kit, in a
program that called the camera library while a camera ran: the setting that writes eight registers in one transfer took
510 us longer on bus 1 than the one that writes two, 514 us on bus 0. Reading a register (five bytes in two
parts) took 530 us and a short write of five bytes 488 us. The kernel's own share, about 50 us for a write and 90 us for a read, is
from the same driver running here. What then remains is 5 us for a start, a start again or a stop, half a bit.
Nothing but the speed 5 was measured: 4 is given the same time (`STANDINS.md`, 96).

## SPI

Controllers 1 (`0xE0A10000`, the motion sensor chip, `motion.md`) and 2 (`0xE0A20000`, the
panel, interrupt 234) clock the bus themselves. Controller 0 is the syscon's: `cmep-io.md`.

| Offset | | |
|---|---|---|
| `0x00`, `0x04` | FIFO | out, in; 128 words |
| `0x08` | control | bit 0: on |
| `0x0C`, `0x14` | divider, format | the clock is taken to be 48 MHz, halved as often as the divider's lower three bits say; the format is kept, its lower bits are those of a word less one |
| `0x10` | run | select while it is 1 |
| `0x18` | empty the FIFOs | bit 0 what goes out, bit 1 what came |
| `0x1C` | how many words interrupt | |
| `0x20`, `0x24` | interrupts on, status | 1 enough words, `0x100` read empty, `0x200` overrun, `0x800` written full |
| `0x28`, `0x2C` | words received, words waiting | |

A word goes out in the moment it is written, and the word that came is there at once. With `--device-times` each takes the time of
its bits instead: 10.7 us for a byte to the motion chip (divider 6, 750 kHz), 2.7 us for a word of 16 bits to the panel (3, 6 MHz; a
console with an LCD has 4). The first word waiting is then on its way and no longer counted at `0x2C`, words follow each other without a
gap, and `0x10` reads 1 until the last one that was begun is out. Two things are assumed (`STANDINS.md`, 96): the source of 48 MHz, which is what the
UARTs and the eMMC's controller have, and that a stop does not wait for what is still in the FIFO. The motion chip's driver gives a frame 1.3 ms before it
looks, so its 59 bytes take less than that.

## Settings

These keep what is written and do nothing (`STANDINS.md`, 72 and 95): PWM (`0xE20C0000`), the
video memory's controller (`0xE8200000`), GRAB (`0xE8301000`) and the audio blocks
(`audio.md`). `map_settings_blocks` in `src/machine/vita_machine.cpp` lists every register.

Tested by `i2c_talks`, `i2c_takes_time`, `spi_master_transfers`, `spi_takes_time`, `gpio_pins`, `gpio_interrupts`,
`register_list_starts` and `vita_machine_set_up_blocks`.
