# The cameras

On this board the camera at the back is on I2C bus 0 and port 0, the one at the front on bus 1
and port 1; from board `0x0060xxxx` on it is the other way round.

| Block | Address | Interrupt |
|---|---|---|
| interface 0, 1 ("CIF") | `0xE3020000`, `0xE3030000` | 166, 168 |
| CSI-2 receiver 0, 1 | `0xE3050000`, `0xE3060000` | 160, 162; the driver leaves them off |
| sensor, OmniVision OV7735 | I2C bus 0 and 1, `0x3A` | |
| clock generator | I2C bus 0, `0x69` | |

## The interface

It puts one picture after another into three buffers in turn. The driver has them in the
compatibility RAM at `0x1C000000`, and has the converter (display.md) make other formats of them.

| Offset | |
|---|---|
| `0x000`, `0x004` | 1 stops, 1 starts |
| `0x008` | bit 0: at work |
| `0x00C`, `0x024` | what comes in, how it is put down. `0x301101` and `0xFF0000` are YCbCr 4:2:2 into three planes; anything else stops the run |
| `0x034`-`0x040` | width, left, height, top |
| `0x04C`, `0x054`, `0x058` | buffer 0: Y, Cb, Cr; the others at `0x078` and `0x084` |
| `0x050`, `0x05C` | bytes from one row to the next: Y; Cb and Cr |
| `0x090` | the buffer to begin with |
| `0x0B4` | the buffer that was filled, from 1 |
| `0x0BC`, `0x0C0` | status, bit 24 for a complete picture, written back to clear; interrupts on |

The receiver (`0x000` and `0x008` on, `0x100` the format) lets pictures through while both are 1.

## The sensor

Byte registers behind 16-bit addresses that count on. `0x300A` is its identity, `0x302A` its
revision, `0x0103` resets it, bit 0 of `0x0100` lets it send. `0x380C` has the clocks of a line and
`0x380E` the lines of a picture, `0x3035`-`0x3037` the clock; from these comes the time from one
picture to the next. `0x4302` is the largest Y in ten bits: 940 when the driver asks for the narrow
range of BT.601, 1023 for the full one. The other registers keep what they are given and change nothing.

What a camera sees is a test card: bars of colour, a white mark that moves, steps of grey
(`STANDINS.md`, 116).

## The clock generator

Byte registers from `0x80`: identity, what is on (bit 3 the cameras' clock), spread.

Tested by `clock_generator_registers`, `camera_sensor_registers` and `camera_port_fills_buffers`.
