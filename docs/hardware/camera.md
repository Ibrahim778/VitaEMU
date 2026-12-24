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
range of BT.601, 1023 for the full one.

What a camera sees is a test card: bars of colour, a white mark that moves, steps of grey
(`STANDINS.md`, 116). No other register changes it.

## The room

With `--scene room` there is a furnished room round the console, made up and drawn by
`src/hw/board/scene.cpp`, with something different in every direction. Both cameras look into it
from how the console is held at that moment (motion.md): the one behind along the console's -z, the
one in front along +z. Only the direction counts; the room is as far away as it needs to be. Then
these registers act too:

| Registers | |
|---|---|
| `0x3800`-`0x3807` | the window: left, top, right, bottom, in the sensor's pixels, the last ones too |
| `0x3808`-`0x380B` | the size it sends; the window is made as small as that |
| `0x3810`-`0x3813` | what is left out at the window's edges, across and down: this is the driver's zoom |
| `0x3814`, `0x3815` | `0x11`: every pixel; `0x31`: every second one |
| `0x3820`, `0x3821` | bits 1 and 2: upside down; the other way round |
| `0x3500`-`0x3502`, `0x350A` | exposure in 16ths of a line, gain in 16ths |
| `0x3503` | bit 0: the exposure is by hand; bit 1: the gain |
| `0x3A0F`, `0x3A10` | the automatic exposure is content between these; the driver's EV steps |
| `0x3A18` | the most gain it takes; the driver's ISO steps |

Both sensors are upside down in the console. For an upright picture the driver sets the flip in both,
and the mirror in the one behind only; so the front camera shows what a mirror shows. The automatic
exposure writes what it chose into its registers, where the driver reads it, and it stays there
when the driver holds it. A window, an increment or half a flip that is not modelled stops the run.
The lens, the light and the sensor's own exposure are ours: `STANDINS.md`, 322 to 325.

The unmodified Panoramic Camera follows the turning console by these pictures. It takes the first frame at the R button and each next one by itself, once the view fits the guide within 3.6 degrees and the motion sensors say that the console is still: under 0.1 radians a second on each axis, and 1 g within a twentieth.

A round of nine in an input file, with the program open and the console upright (`tilt 90 0`): `push r`, then every 7 seconds `turn -40 in 4000`, `turn -80 in 4000` and so on, the last 5 degrees further (`turn 35 in 4000`). It then stitches them by itself; the round button does so earlier.

## The clock generator

Byte registers from `0x80`: identity, what is on (bit 3 the cameras' clock), spread.

Tested by `clock_generator_registers`, `camera_sensor_registers`, `camera_port_fills_buffers`,
`scene_directions`, `camera_sees_the_scene` and `camera_exposes`.
