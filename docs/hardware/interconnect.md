# Bus firewalls, interconnect and other set-up blocks

Blocks on the ARM's bus that SKBL writes a few settings to between progress codes `0x83`
and `0x88`, and that do nothing in the emulator. The addresses, offsets and values come
from a trace of the 3.65 loader; the block names are psp2's. The Cmep's bus has none of
them.

The model is `RegisterList` (`src/hw/register_list.h`): a named list of 32-bit registers.
W: a write is kept, a read stops the run, because nobody has seen what the register reads
as. RW: gives back what was written. Any other offset stops the run
(`docs/STANDINS.md`, 72).

| Base | Name in reports | Registers | What SKBL writes |
|---|---|---|---|
| `0xE8000000` | `sonyregbus` | `+0x10` W | `0xA` |
| `0xE8301000` | `grab` | `+0x210` W | 1, with default DIP switches only |
| `0xEC070000 + n * 0x100000`, n = 0-5 | `interconnect n` | `+0x78 +0x7C` W | `0x400` and 0 for n = 5, zeros for the others |
| `0xEC560000` | `lpddr1 firewall` | `+0x880 +0x884 +0x888 +0x88C` W | an address with flags, 0; 1, 0 |
| `0xEC060000` | `lpddr0 firewall` | `+0x480 +0x484` W, `+0x488 +0x48C` RW | the same; the second pair is read back |

The pairs are 64-bit stores of the loader, which arrive as two writes of 32 bits.

Tested by `register_list_kinds` and, from ARM code, `vita_machine_soc_map`.
