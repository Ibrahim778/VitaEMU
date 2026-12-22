# DDR controller, `0xE6000000`

Source: psp2 `security/second_loader/ddrc.c`, read as specification. Only what the
loader's memory initialisation touches is modelled; anything else stops the run.

| Offset | Width | Behaviour |
|---|---|---|
| `0x8000 + 8n` | 8, write | command for channel n (0-3): 1 → state 1, 2 → state 2, 5 → state 4 (resume). Other commands are not modelled |
| `0x8020` | 32, read | channel states, one nibble each |
| `0x8100 + 8n` | 32, write | mode-register write: value in bits 15:8, register number in bits 7:0 |
| `0x8120 + 8n` | 32 | mode-register read: write the number, read `value << 8 | number`. Only registers 5 (vendor) and 8 (type and density) answer |
| `0x0000`, `0x0020`-`0x0094` (pairs at +0 and +4 of each 0x10), and the `0x8030`-`0x83B4` registers in the loader's tables | 32 | hold what was written |

The channel count comes from the SoC revision word (four unless its top bit is set).
The loader accepts a part by vendor and density: vendor 1 with density code 4 on four
channels (configuration 0), density 5 on two or four channels, or vendor 3 with
density 6. Total size is channels × (8 MiB << density code).

The model's part is vendor `0x01`, mode register 8 = `0x10`: four channels of
128 MiB, 512 MiB in all. A state change is immediate. The DRAM itself is mapped from
power-on whatever the controller's state (`docs/STANDINS.md`).
