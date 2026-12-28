# HDMI

A development kit has an HDMI socket. The picture goes from an IFTU through DSI head 1
([display.md](display.md)) to a **transmitter**, an Analog Devices ADV7533 (Sony calls it AD80244),
and from there down the cable. Sources: the henkaku wiki's pages on HDMI, I2C and DSI, the
instructions of `hdmi.elf`, and runs of the 3.65 TOOL firmware.

`vitaemu run --hdmi` puts the transmitter on its bus and a monitor on the cable. With `--window` its picture can be
seen live (`M`), and with `--hdmi FILE` what it shows at the end of the run is written. An input script moves the cable: `hdmi out`,
`hdmi in`. Without `--hdmi` nobody answers on the bus, as if the chip were missing, and the firmware
goes on without HDMI.

## How the firmware learns of a cable

From the transmitter alone; neither the syscon nor the multi connector has a part in it.

1. `hdmi.elf` looks at the hardware's number, and goes on for kits and for the PlayStation TV. It
   asks the transmitter who it is. No answer: no HDMI, for as long as the console is on.
2. The transmitter raises its line, GPIO 0 pin 13, when a plug goes in or out. The driver takes it as a
   level (interrupt mode 0, sub-interrupt 13 of interrupt 249; `STANDINS.md`, 33 and 236).
3. The driver switches the transmitter on, waits for the monitor's EDID and reads it.
4. On a kit `av_config` then switches head 1 on by itself, with 1280 x 720 at 59.94 Hz unless a setting
   says otherwise, and HDMI's sound.

## The transmitter

On I2C bus 1, four maps of 256 registers; the first byte of a transfer says where, and it counts up.

| Address, 7 bits | Map |
|---|---|
| `0x3D` | main |
| `0x3E` | CEC and DSI, once main `0xE1` holds `0x7C` |
| `0x38` | packets for the monitor |
| `0x3F` | the monitor's EDID, 256 bytes at a time |

What has an effect, in the main map:

| Register | |
|---|---|
| `0x41` | bit 6: off. Set at the start, and when the plug goes out |
| `0x42` | bit 6 a plug is in, bit 5 a monitor is felt (only while the chip is on) |
| `0x18`-`0x2F` | the colour converter: bit 7 on, bits 5 and 6 double what comes out once or twice, then for red, green and blue three factors (13 bits, 4096 is 1) and what is added. The firmware has it on, and red, green and blue come out as they went in |
| `0x4B` | bit 6: tell the monitor to stay dark |
| `0x57`, `0x58` | two bytes of the packet about the picture: which numbers are black and white (bits 2 and 3), and the number of the timing |
| `0x92`, `0x94`, `0x95` | interrupts on, for `0x93`, `0x96` and `0x97` |
| `0x96` | bit 7 plug, bit 6 monitor felt, bit 2 the EDID has been read, bit 1 HDCP is done; 1 clears |
| `0x97` | bit 7 HDCP has failed, bit 6 the receiver's number is in `0xBF`-`0xC3`, bit 5 a CEC message was sent, bit 3 nobody took it; 1 clears |
| `0x9E` | bit 4: a picture comes over DSI |
| `0xA1` | bits 2-5: outputs off |
| `0xAF` | bit 7: begin HDCP; bit 2 is always 1 |
| `0xC4`, `0xC9` | which 256 bytes of the EDID; bit 4 going up reads them again |
| `0xC8` | the end of HDCP: `0x42`, nobody answered |
| `0xD5` | bit 0: black |

In the other, `0x03` bit 7 switches the output on, and the numbers in `0x28`-`0x37` say what the timing is.
The other registers that the driver has are kept, and do nothing here. Any further one stops the run, as
do a test picture and colours sent as Y, Cb and Cr (`0x16`, `0x55`).
The driver uses CEC only on a real PS TV, or on a kit that does as one (DIP switch 152) and has QA flags; a generated kit has none.
In the CEC map a message is at `0x70`, its size at `0x80`, `0x81` bit 0 sends it, `0x82` bits 4-6 are how often it is tried again,
and `0x84` counts the refusals: the numbers of an ADV7511 and `0x70`. 3.74 asks first whether address 4 is taken. Nobody answers here
(`STANDINS.md`, 408).

## The monitor

Nobody's: maker `ZZZ`, made up. It takes 1280 x 720, 720 x 480 and, in two fields, 1920 x 1080, all at 60 Hz, and stereo
sound, and says it is HDMI. A picture in fields is written as the last two of them, line by line
([display.md](display.md#pictures-in-two-fields)). It has no HDCP, and the transmitter no key: nothing is made up for either
(`STANDINS.md`, 237). The kit's firmware does not ask for HDCP: in a run it never sets `0xAF` bit 7, and it
lets the picture through. A retail PlayStation TV always asks, by the wiki, and its transmitter
shows nothing without it; such a console stays dark here. Seen with 3.74: it asks every 0.52 s, and keeps `0x4B` bit 6 set.

`--pretend-hdcp` has the transmitter say that the monitor has HDCP and took it (`STANDINS.md`, 412). Only the answer is made up: there
is no key, nothing is encrypted, and the receiver's number is nobody's. 3.74 then waits for two interrupts: `0x97` bit 6, after which it reads
the number and `0xBE`, and `0x96` bit 1, after which it writes `0x80` to `0x4B` and the picture comes. If the second
does not come it begins again after 5.1 s.

The firmware sends television colours, black at 16 and white at 235; the monitor makes the full range of
them again (`STANDINS.md`, 238).

In the window the monitor's picture is drawn beside the machine, on another thread, and begins with a copy of
the buffer. This has to begin when head 1 takes the buffer, not when the panel does: the two heads run apart, and the home
screen draws into a buffer again as soon as it is no longer shown. Of a picture in fields the window shows all lines of the
buffer whose field is on its way, where the file has the last two fields as they were sent. What the machine does
is the same whether anybody looks or not.

## The clock of the picture

Pervasive has thirteen words for each head, at `0x3180` (head 0) and `0x3100` (head 1): the resets at
`+0x00`, `+0x04` and `+0x08`, the pixel's width in clocks at `+0x20`, whether the first stage is used at
`+0x24` bit 4, and three words for each of two stages, at `+0x30` and `+0x40`.

    clock = 27 MHz x [M1 / (R1 x P1)] x M2 / (R2 x P2) / 4

In a stage's first word bits 0-7 are M - 1, bit 8 doubles it, and bits 16-23 are R - 1; in its second
bits 8-11 are P - 1. A count of a DSI line is two of these clocks. The formula was found
from the twenty settings in the kernel. Seventeen carry the frequency it gives, and two more, whose own
number is another one, agree with their name; for one of those the wiki has it measured (39.273 MHz a
pixel). The last has bits 9 and 10 in a first word, whose meaning is not known: with them, or a reset
held, there is no clock, and starting the head stops the run. The panel's clock
is made the same way (`STANDINS.md`, 235; `pixel_clocks`, `panel_clock`).

## Sound

With a monitor there the firmware sends all sound by DMA to S/PDIF's port at `0xE04D8000`, and the codec
gets silence. `--sound` and `--window` have both, so nothing is lost when the cable goes in
([audio.md](audio.md); `STANDINS.md`, 239).

Tested by `hdmi_registers`, `hdmi_hot_plug`, `hdmi_interrupt_enables`, `hdmi_without_hdcp`, `hdmi_pretends_hdcp`, `hdmi_shows`,
`hdmi_range`, `hdmi_monitor`, `hdmi_in_the_machine`, `hdmi_fields`, `hdmi_script`, `pixel_clocks`, `dsi_clock_of_the_mode`,
`sound_over_hdmi` and `gpio_level_interrupts`.
