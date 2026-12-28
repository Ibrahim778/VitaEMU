# The Cmep machine: memory map and small devices

What `src/machine/cmep_machine.cpp` assembles. The keyring, Bigmac, the MeP core and
pervasive have pages of their own.

## Memory

| Address | Size | What |
|---|---|---|
| `0x00040000` | 128 KiB | SRAM. first_loader loads a loader here |
| `0x00800000` | 128 KiB | the same SRAM again; the loaders are linked to run here |
| `0x00310000` | 64 KiB | cache tag memory, cleared by the loader |
| `0x1F000000` | 32 KiB | secure SRAM |
| `0x1F840000` | 128 KiB | secure SRAM |
| `0x40000000` | 1 GiB | DRAM |

Anything else, including the boot ROM's address, is unmapped: an access stops the run
and the report names the address.

## Devices

| Address | Device |
|---|---|
| `0xE0000000` | mailbox |
| `0xE0010000` | boot status |
| `0xE0020000` | status block |
| `0xE0030000` | keyring control |
| `0xE0040000` | big-number unit (`docs/hardware/bignum.md`) |
| `0xE0050000` | Bigmac |
| `0xE0060000` | keyring read-out window |
| `0xE0070000` | eMMC crypto engine |
| `0xE0100000` | GPIO port 1 |
| `0xE0A00000` | SPI port 0, to the syscon (`docs/hardware/syscon-model.md`) |
| `0xE0B00000` | SD host controller 0, to the eMMC (`docs/hardware/sdif-emmc.md`) |
| `0xE2030000` + `0x10000` x port | UART 0-6 |
| `0xE20A0000` | GPIO port 0 |
| `0xE3100000` | pervasive |
| `0xE6000000` | DDR controller (`docs/hardware/ddrc.md`) |

Not built, because no Cmep program was seen to use them: the DMAC, and SD host controllers and
SPI ports other than the two above.
What the ARM has on its bus: `docs/hardware/interconnect.md`.

### Mailbox

Four words each way, of which the first two are used:

| Offset | Cmep's side | ARM's side | Line |
|---|---|---|---|
| `+0x00` | sets the word | clears the bits written as ones | ARM interrupt 200 while not 0 |
| `+0x04` | sets the word | clears the bits written as ones | ARM interrupt 201 while not 0 |
| `+0x10` | clears the bits written as ones | sets the bits written as ones | Cmep channel 8 while bit 0 is set |
| `+0x14` | clears the bits written as ones | sets the bits written as ones | Cmep channel 9 while not 0 |
| `+0x40` | takes back its word 0; all ones only | not there | |
| `+0x44` | takes back bits of its word 1 | not there | |
| `+0x54` | not there | takes back bits of its word 1 | |
| `+0x48`, `+0x4C` | takes all ones, no effect | not there | |
| `+0x58`, `+0x5C`, `+0x18`, `+0x1C` | not there | takes all ones, all ones, 0, 0, no effect | |

The first four read back on both sides; the others cannot be read. Everything else, the
third and fourth words themselves included, stops the run (`docs/STANDINS.md`, 46, 48, 78).

`+0x00` is the word the Cmep leaves for the ARM: first_loader writes 1, second_loader
ORs in `0x604` on success ("release the ARM") and `0x608` on failure ("hold it"), and
on success its exit code then writes `0x700` just before it sleeps. On 3.65 the writes
seen are `0x605` then `0x700`, or `0x609` alone. It is storage; the model also keeps
the first 64 values written since reset, which is what `vitaemu run` judges
second_loader by. secure_kernel uses the low 16 bits for a message code (`0x101`,
`0x102`, an answer of 1 or `0x80xx`) and the high 16 bits for flags (`0x00010000` a
module exited, `0x00020000` panic, `0x00040000` a log line is ready); after writing
either half it waits until that half reads 0, so the ARM acknowledges by clearing it.
On the ARM's bus the same word is at the same address, and a write there clears the
bits that are ones.

`+0x10` is the word the ARM leaves for the Cmep: one register. first_loader, on its
second run, waits for bit 0 and takes the word, bits 1:0 cleared, as the address of the image to load.
secure_kernel reads a request word there (bit 0 valid, bits 15:8 the request, bits
23:16 the size of its arguments) and clears it by writing `0xFFFFFFFF`: bits written
as 1 are cleared. The Cmep's interrupt channel 8 is high while bit 0 is set. A write
from the ARM's side sets the bits that are ones and leaves the rest: SKBL writes the
shared buffer's address first and then 1, and secure_kernel takes both from one read
(tried on the real 3.65 pair: with a write that replaces the word it never answers).

`+0x04` and `+0x14` are a second channel. On it the kernel's loader and the module
decrypter `kprx_auth_sm` talk: the ARM sets `+0x14`, the module answers in `+0x04`, and
each takes what it has read by writing it back. As with `+0x10`, an ARM core's turn
ends when it posts to a Cmep that sleeps, so that when the Cmep sees the word does not
depend on the emulator's slices. The other way the Cmep's turn ends with the write that raises
interrupt 200 or 201 for a core (`vita_machine_cmep_line_in_time`).

`+0x40` to `+0x5C` are written with all ones when a side starts. That they take back the
side's own words is read from the pattern: one register for each word, each written only
by the side that sets that word.

A Cmep reset clears `+0x00`, its history and `+0x04`, and leaves `+0x10` and `+0x14`
alone: the ARM posts the image address before first_loader runs.

### Boot status (`0xE0010004`)

Read-only. second_loader requires `(value & 5) == 5` with bit 3 clear; stage 0 sets 5.
secure_kernel requires exactly `0x80000005`, which stage 0 sets on the second load
(after a Cmep reset); the meaning of bit 31 as "second start" is this project's
reading of those two checks (`docs/STANDINS.md`, 46). A Cmep reset clears the word.

The ARM has this address too (`src/hw/soc/cmep_control.cpp`). `+0x00`, which the Cmep
does not have, is the Cmep's reset: 1 holds it, 0 lets it go, it reads back, and any
other value stops the run. `+0x04` is the boot status, read-only: once the Cmep has
been let go its boot ROM waits for an image's address, and the word reads `0x80000005`.
SKBL reads it once there. What the ROM does then is host code (`VitaMachine::first_loader`,
`docs/boot/stage0.md`): it answers 1 in the mailbox for an image it takes and 2 for one
it refuses.

### Status block (`0xE0020000`)

| Offset | Behaviour |
|---|---|
| `+0x000`, `+0x004` | storage. The loader writes `0x00030003` and 0 before it finishes |
| `+0x020` | "bignum done": set by the big-number unit when an operation finishes, cleared by writing ones |
| `+0x100`-`+0x13C` | sixteen key words: write-only, read as zero, never traced |

### eMMC crypto engine (`0xE0070000`)

`+0x00` (control), `+0x08` (two key slot numbers, `0x020E020F`) and `+0x14` are
storage. What the engine does to data is not established.

### GPIO

| Offset | Behaviour |
|---|---|
| `+0x00` | direction, 1 = output |
| `+0x04`, `+0x34` | pin levels: outputs as driven, inputs as supplied |
| `+0x08`, `+0x0C` | set, clear (write-only) |
| `+0x10` | enable. Port 0 only: storage, with no effect on the pins. Not modelled on port 1 |
| `+0x14`, `+0x18` | interrupt mode, two bits a pin: 2 a rising edge, 3 a falling one |
| `+0x1C`-`+0x2C` | five interrupt masks, for the ARM ([lowio-blocks.md](lowio-blocks.md)) |
| `+0x38`-`+0x48` | five latched status words: write ones to clear |

Port 0 pin 7 is driven high by second_loader at its start. Bits 16-23 of port 0 are a
progress display on development hardware; a write there is shown as the event
`progress`.

The ARM boot loader uses port 0 for that display only. It ORs `0xFF0000` into the
direction word, writes `0xFF0000` to `+0x10`, and shows a code by writing the bits
that are not in it to `+0x0C` and then the bits that are in it to `+0x08`. The event
comes from the set write, so each code is one event (`gpio_arm_side`). What `+0x10`
gates on hardware is not known (`docs/STANDINS.md`, 57).

### UART

Transmit only. `+0x04`, `+0x10`, `+0x20`, `+0x30`, `+0x40`, `+0x50` and `+0x60` are
storage; `+0x64` takes any write and reads 0; `+0x28` (status) reads `0x300`; a write
to `+0x70` sends the low byte. Complete lines are shown as `uart` events, with
anything that is not printable text escaped.

Status `0x100` is "room to send" and `0x200` is "nothing in flight". second_loader
looks at `0x100` only. The ARM boot loader waits for `0x100` before each byte and for
`0x200` after it, and for `0x200` once after setting a port up. A byte is gone the
moment it is written, so both bits are always set (`docs/STANDINS.md`, 55). With
`--device-times` a character takes ten bits: the clock is 48 MHz by 16 and by the lower half of the
port's clock generator in pervasive (`0x5000 + 4n`), where 26 gives 115,200 baud and bit 16 turns
it on. The text is still shown as it is written (`uart_takes_time`).

`+0x64` is two things to its two users: second_loader writes `0x101` and waits for 0
(a reset that finishes), the ARM boot loader writes `0x10001` as the last set-up word
but one and never reads it. Reading 0 serves both.

The ARM boot loader's set-up of a port, in order: `+0x04` = 0, the port's clock
generator in pervasive, `+0x20`, `+0x10`, `+0x30`, `+0x60`, `+0x40`, `+0x50`, `+0x64`,
`+0x04` = 1 (`uart_idle_status`).
