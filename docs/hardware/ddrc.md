# DDR controllers, `0xE6000000` and `0xE5880000`

Source: psp2 `security/second_loader/ddrc.c`, read as specification. Only what the
loader's memory initialisation touches is modelled; anything else stops the run.

| Offset | Width | Behaviour |
|---|---|---|
| `0x8000 + 8n` | 8 or 32, write | command for channel n (0-3): 1 → state 1, 2 → state 2, 4 and 5 → state 4 (4: from the kernel, before a restart or a switch-off; 5: resume). Other commands are not modelled |
| `0x8020` | 32, read | channel states, one nibble each |
| `0x8100 + 8n` | 32, write | mode-register write: value in bits 15:8, register number in bits 7:0 |
| `0x8120 + 8n` | 32 | mode-register read: write the number, read `value << 8 | number`. Only registers 5 (vendor) and 8 (type and density) answer |
| `0x0000`, `0x0020`-`0x0094` (pairs at +0 and +4 of each 0x10), and the `0x8030`-`0x83B4` registers in the loader's tables | 32 | hold what was written |

The channel count comes from the SoC revision word (four unless its top bit is set).
The loader accepts a part by vendor and density: vendor 1 with density code 4 on four
channels (configuration 0), density 5 on two or four channels, or vendor 3 with
density 6. Total size is channels × (8 MiB << density code).

The model's part is vendor `0x01`, mode register 8 = `0x14`: four channels of
256 MiB, 1 GiB in all, and that is what is mapped (`MachineOptions::dram_bytes`).
second_loader takes the size from the part, not from the DIP switches (seen: 512 MiB
with `0x10`, 1 GiB with `0x14`, on both kinds of console), and leaves it in the KBL
Param at `+0x64` and in keyring slot 0x513. A state change is immediate. The DRAM itself is mapped from
power-on whatever the controller's state (`docs/STANDINS.md`).

## A shop console's memory

With `--retail-memory` the revision word is `0x80000042`: bit 31 says that there is no second controller, and with bits 28 and 29 clear the
loader counts two channels of the part above. That is 512 MiB, and it is what is mapped; nothing answers at `0xE5880000` and `0x80000000`.
A console made with `--release` and the consumer firmware starts with it to the first setup, and one with the kit's firmware to the home screen. The
consumer firmware on a console in development mode does not: its kernel starts the kit's debug modules, which expect the kit's upper
half, and panics after `SceDeci4pSDfMgr`. No loader of a shop console was run: the firmware here is the one for kits.

## The second controller

SKBL starts a second controller at `0xE5880000` on a console whose DIP switches are the
defaults of a development kit (seen in the 3.65 loader; with `--dip 32` it does not
touch it). It is driven like the first: the same settings, commands as 32-bit writes on
channels 0 and 1, status `0x11`, then mode register 2 on both. It also writes `0x80A8`,
which second_loader does not use on the first. The model is the same class, `Ddrc`,
under the name `ddrc 1`, and only the ARM's bus has it. Its memory is a bank of 16 MiB
at `0x80000000` (`MachineOptions::dram2_bytes`), there but with `--retail-memory`, whatever the controller's state
(`docs/STANDINS.md`, 70 and 71). SKBL never asks which part it is; the model's is the same as the first's.

SKBL also writes the first controller's `0x90` and `0x94`. The 3.65 loader puts
`0x00EC0004` in `0x94`, where psp2 has `0x00EC0604`.
