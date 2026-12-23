# The ARM side's private peripherals: SCU and level 2 cache controller

The Cortex-A9 MPCore has a block of memory-mapped registers of its own (the snoop
control unit, the interrupt controller, timers), and the Vita puts a PL310 level 2
cache controller beside it. The boot loader uses `0x1A000000` as a constant for the
block; it never asks the core where it is.

This page covers what `src/hw/arm` models: only what the secure kernel boot loader
(SKBL) touches before progress code `0x88`. The evidence for the snoop control unit is
the psp2 reconstruction of SKBL's reset code ("the source says"), and for the level 2
cache controller a trace of the 3.65 loader; nothing here was read from a console. An offset that is not listed does not exist in the model: touching it stops
the run. All accesses are 32 bits.

`VitaMachine` maps these devices into the ARM's address space; the classes are also
tested on their own (`scu_registers`, `pl310_registers` in `tests/tests_hw.cpp`).

## Snoop control unit (`Scu`, `0x1A000000`, size `0x100`)

Core 0 programs it once, after its first-level cache invalidate and before it wakes
the other cores:

| Offset | Name | What SKBL does | Model |
|---|---|---|---|
| `+0x00` | control | writes 0 (off); at the end reads, ORs in `0x61`, writes | storage |
| `+0x0C` | invalidate all in secure state | writes `0xFFFFFFFF` | storage |
| `+0x30` | diagnostic control | reads, ORs in 1, writes (an erratum workaround) | storage |
| `+0x50` | access control | reads, ORs in `0xF`, writes: every core may write the SCU | storage |
| `+0x54` | Non-secure access control | reads, ORs in `0xFFF`, writes | storage |

Storage means the word reads back what was last written and starts at 0; nothing
happens in the emulator when it changes.

The names are the Cortex-A9 MPCore technical reference manual's, except `+0x30`: that
word is not in the manual's register list and is known from ARM's workaround for
erratum 764369, which is what the loader's write of bit 0 is. By the manual, control
bit 0 enables the unit and bits 5 and 6 (the rest of `0x61`) let the unit and the
interrupt controller's clocks stop while idle; address filtering is bit 1, which the
loader leaves clear. Also by the manual, `+0x0C` is write-only and the access control
word is `0xF` after reset, where the model reads back the last write and starts at 0.
The loader cannot see either difference: it never reads `+0x0C`, and it only ORs
`0xF` into `+0x50` (`docs/STANDINS.md`, 56). The manual was not open while this was
written and no console was asked; the offsets themselves are from the loader's source.

The configuration word at `+0x04` (number of cores, which are in SMP mode), the power
status word at `+0x08` and the filtering registers at `+0x40`/`+0x44` are not read by
the boot code before `0x83` and are not modelled.

## Level 2 cache controller (`Pl310`, `0x1A002000`, size `0x1000`)

| Offset | Name | What SKBL does | Model |
|---|---|---|---|
| `+0x000` | cache ID | reads it before each set-up | reads `0x410000C7`, a value of the model's (`docs/STANDINS.md`, 56); a write stops the run |
| `+0x100` | control | every core writes 0 at reset; bit 0 set once the cache is set up | storage |
| `+0x104` | auxiliary control | `0x60090001`; bit 20 added on a console with default DIP switches | storage |
| `+0x108`, `+0x10C` | tag and data RAM latency | 0 and `0x131` | storage |
| `+0xF60` | prefetch control | `0x21000000` | storage |
| `+0xF80` | power control | 2 | storage |
| `+0x730` | cache sync | writes 0, then reads until bit 0 is 0 | no effect; reads 0 |
| `+0x770` | invalidate a line by physical address | 1152 lines, after `0x87` | no effect; reads 0 |
| `+0x77C` | invalidate by way | writes `0xFFFF`, then reads until it is 0 | no effect; reads 0 |

The names are the PL310 technical reference manual's. The model has no level 2 cache:
every core and device sees memory directly, so there is nothing to invalidate, and an
operation is over when it is asked for. The clean operations and the lockdown registers
have not been seen in use and stop the run.
