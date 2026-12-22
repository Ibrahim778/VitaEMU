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
| `0x40000000` | 512 MiB | DRAM |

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

Not built yet: the DMAC, SD host controllers and SPI ports other than the two above,
and everything on the ARM side.

### Mailbox

`+0x00` is the word the Cmep leaves for the ARM: first_loader writes 1, second_loader
ORs in `0x604` on success ("release the ARM") and `0x608` on failure ("hold it"), and
on success its exit code then writes `0x700` just before it sleeps. On 3.65 the writes
seen are `0x605` then `0x700`, or `0x609` alone. It is storage; the model also keeps
the first 64 values written since reset, which is what `vitaemu run` judges the boot
by. The words the ARM writes and the interrupt belong to a later stage.

### Boot status (`0xE0010004`)

Read-only. second_loader requires `(value & 5) == 5` with bit 3 clear; stage 0 sets 5.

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
| `+0x14`, `+0x18` | interrupt mode, two bits a pin |
| `+0x1C`-`+0x2C` | five interrupt masks: storage |
| `+0x38`-`+0x48` | five latched status words: write ones to clear |

Port 0 pin 7 is driven high by second_loader at its start. Bits 16-23 of port 0 are a
progress display on development hardware; a write there is shown as the event
`progress`.

### UART

Transmit only. `+0x04`, `+0x10`, `+0x20`, `+0x30`, `+0x40`, `+0x50` and `+0x60` are
storage; `+0x64` (reset) reads 0; `+0x28` reads `0x100` (ready to send); a write to
`+0x70` sends the low byte. Complete lines are shown as `uart` events, with anything
that is not printable text escaped.
