# Power chips and battery

The syscon ([ernie.md](ernie.md)) has two chips on its own I2C bus. Its 3.65 firmware decides
what is modelled: what it sends is what they take, and anything else stops the run. The names of
the registers and of their bits come from a reconstruction of the firmware's sources, the
gauge's commands from their match with TI's bq27520. None of this was measured on a console.

## The bus

`K0rI2c` is the syscon's IICA as a master: start, repeated start, stop, a byte sent (interrupt
after nine clocks), a byte received (after eight, then the ninth with or without an
acknowledge). An address without a chip is not acknowledged.

## Power controller, `0xD0`

Registers of 16 bits, the high byte first; one write may set several.

| Register | Holds |
|---|---|
| `0x0F`, `0x81`-`0x84` | the levels of its regulators |
| `0x60` | the power LED's brightness |
| `0xA0`-`0xA4` | what is switched on, a bit for each rail or device |
| `0xA5`-`0xA7`, `0xAA`, `0xAB` | the LEDs and more switches |
| `0xD0` | its revision, read only |

Nothing follows from a value: no part of the console loses its power because a bit here is clear.

## Charger and gauge, `0xA4`

The firmware's settings put the charger's registers from `0xA0` and the gauge's commands below,
at one address.

Charger, two bytes each:

| Register | Holds |
|---|---|
| `0xA0` | version `80 31`. The firmware looks after the charge only with `80` first |
| `0xA1` | status. First byte: bit 0 adapter, bit 1 battery, bit 2 charging. Second: bit 5 the adapter's charge on |
| `0xA2` | the USB side: 0, no cable |
| `0xA3` | control. First byte bit 6: charge from the adapter. Second byte bit 7: battery charge off |
| `0xA4`-`0xA8` | currents and settings, kept as written |

Gauge, 16 bits, the low byte first: `0x06` temperature and `0x20` its own (0.1 K), `0x08` mV, `0x10`
remaining mAh, `0x12` full, `0x3C` design, `0x14` mA (signed), `0x16` minutes to empty, `0x28` health,
`0x2A` cycles, `0x2C` percent. `0x00` takes the orders 1 (device `0x0520`), 2 (firmware), 3
(hardware), `0x11` (hibernate) and `0x41` (reset). `0x3E`, `0x3F`, `0x40` read one word of the maker's
block in data flash, the data's version.

## The battery

`Battery` (`src/hw/board/battery.h`) is what the chips report: by default 80 %, 3950 mV, 250 mA out,
25 C, no charger. `ErnieConfig::battery` sets it at the start, `ErnieBoard::set_battery` later; the
firmware sees a change within 6 s. Nothing moves by itself: charging does not raise the level.

The syscon's commands for it (`0x0800` power status, `0x0900`, `0x0901`, `0x0980`-`0x098C`) answer
from these.

## The modem's line

P12.6, the 3G modem's status, reads low: no modem is powered. With it high the firmware waits 9 s at a
switch-off before the power button counts again, and with the chips answering, a cold reset leaves
P9.5 low.

## Times, with the button held from the start

Board power (P9.5) at 2190 ms, link (P5.6) at 2215 ms, the SoC's reset (P1.7) at 2237 ms; without the
chips they were 1741, 1745 and 1769 ms. Off (`0x00C0`) puts the SoC into reset after 15 ms and P9.5
goes low after 426 ms; the button then switches it on in 1.6 s.

## Sleep

A short press on the power button darkens the panel; about 15 s later the kernel's idle timer puts the console to sleep. It
stores its state and sends the syscon `0x00C0`, whose first byte says what is wanted: 0 off, 1 sleep, `0x11` sleep and
wake at once.

| | Off | Sleep |
|---|---|---|
| SoC's reset (P1.7) | low | low |
| P9.1, P9.2, P1.5 | low | high: the memories keep their power |
| Board power (P9.5) | low | low |
| Time from the button to the SoC | 1620 ms | 64 ms; 508 ms by itself for `0x11` |
| Wake-up reason (command `0x0010`), second byte `0xFF` | `0x14` | `0x80`; `0x8A` for `0x11` |

DRAM, CDRAM and the second bank of secure RAM keep what they hold. Everything else on the SoC begins anew: the emulator
builds a new machine around the three memories and the syscon that never stopped. How the loader goes on:
[second-loader.md](../boot/second-loader.md#waking-up).
Tested by `ernie_real_sleep` and `ernie_machine_sleep`.
