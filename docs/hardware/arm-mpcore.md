# The ARM side's private peripherals: SCU and level 2 cache controller

The Cortex-A9 MPCore has a block of memory-mapped registers of its own (the snoop
control unit, the interrupt controller, timers), and the Vita puts a PL310 level 2
cache controller beside it. The boot loader uses `0x1A000000` as a constant for the
block; it never asks the core where it is.

This page covers what `src/hw/arm` models: only what the secure kernel boot loader
(SKBL) touches before progress code `0x83`. The evidence for each offset is the psp2
reconstruction of SKBL's reset code ("the source says"; nothing here was read from a
console). An offset that is not listed does not exist in the model: touching it stops
the run. All accesses are 32 bits.

A later task maps these devices into the ARM's address space; the classes are built
and tested on their own (`scu_registers`, `pl310_control_only` in `tests/tests_hw.cpp`).

## Snoop control unit (`Scu`, `0x1A000000`, size `0x100`)

Core 0 programs it once, after its first-level cache invalidate and before it wakes
the other cores:

| Offset | Name (ARM's) | What SKBL does | Model |
|---|---|---|---|
| `+0x00` | control | writes 0 (off); at the end reads, ORs in `0x61`, writes | storage |
| `+0x0C` | invalidate all in secure state | writes `0xFFFFFFFF` | storage |
| `+0x30` | diagnostic control | reads, ORs in 1, writes (an erratum workaround) | storage |
| `+0x50` | access control | reads, ORs in `0xF`, writes: every core may write the SCU | storage |
| `+0x54` | Non-secure access control | reads, ORs in `0xFFF`, writes | storage |

Storage means the word reads back what was last written and starts at 0; nothing
happens in the emulator when it changes. On hardware `+0x0C` is write-only, the access
control word starts at `0xF`, and control bit 0 turns on the address filtering and
coherency the unit exists for. None of that is visible to the loader, which only ORs
bits in (`docs/STANDINS.md`, 56).

The configuration word at `+0x04` (number of cores, which are in SMP mode), the power
status word at `+0x08` and the filtering registers at `+0x40`/`+0x44` are not read by
the boot code before `0x83` and are not modelled.

## Level 2 cache controller (`Pl310`, `0x1A002000`, size `0x1000`)

| Offset | Name | What SKBL does | Model |
|---|---|---|---|
| `+0x100` | control | every core writes 0 at reset: cache off | storage |

That is all before `0x83`. The cache ID word, auxiliary control, the RAM latency words,
prefetch and power control, and the sync and invalidate-by-way operations are used
when SKBL sets the cache up after `0x85`; they belong to stage 2 and stop the run
until then. The model has no level 2 cache, so the control word does nothing.
