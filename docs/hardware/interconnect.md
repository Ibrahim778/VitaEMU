# Bus firewalls, interconnect and other set-up blocks

Blocks on the ARM's bus that SKBL writes a few settings to between progress codes `0x83`
and `0x88` and after it, and that do nothing in the emulator. The addresses, offsets and values come
from a trace of the 3.65 loader; the block names are psp2's. The Cmep's bus has none of
them.

The model is `RegisterList` (`src/hw/register_list.h`): a named list of 32-bit registers.
W: a write is kept, a read stops the run, because nobody has seen what the register reads
as. RW: gives back what was written. Any other offset stops the run
(`docs/STANDINS.md`, 72).

| Base | Name in reports | Registers | What SKBL writes |
|---|---|---|---|
| `0xE8000000` | `sonyregbus` | `+0x10` W | `0xA` |
| `0xE8301000` | `grab` | `+0x210` W | 1, with default DIP switches only; `+0x200 +0x204`, the port stops, are in [psp.md](psp.md) |
| | | `+0x880 +0x980 +0xA80 +0xB80 +0x80C +0x90C +0xA0C +0xB0C` W | the secure world's share of four blocks of memory, after `0x88` |
| `0xE3000000` and six more | `dmac n` | see [dmac.md](dmac.md) | set up after `0x88`, not used |
| `0xEC070000 + n * 0x100000`, n = 0-5 | `interconnect n` | `+0x78 +0x7C` W | `0x400` and 0 for n = 5, zeros for the others |
| `0xEC560000` | `lpddr1 firewall` | `+0x880 +0x884 +0x888 +0x88C` W | an address with flags, 0; 1, 0 |
| `0xEC060000` | `lpddr0 firewall` | `+0x480 +0x484` W, `+0x488 +0x48C` RW | the same; the second pair is read back |
| | | `+0x4A0 +0x4A4 +0x4A8 +0x4AC` RW | another pair of the same form, read before and after |

The pairs are 64-bit stores of the loader, which arrive as two writes of 32 bits.

Tested by `register_list_kinds` and, from ARM code, `vita_machine_soc_map`.

## The performance monitor, `0xE50D0000` (size `0x2000`)

psp2 `perfmon_regs.h`; `PerfMonitor`. A development kit starts `ScePamgr` (switch 212), which sets the trace off and
switches the timebase on. The first page is the one mapped into processes; the timebase (`+0x88`, `+0x8C`) and a bank for marks are there.
It counts 333 to a microsecond of the machine's time while bit 0 of the control (`+0x10BC`) is set, and starts from
`+0x10C0` and `+0x10C4` (the lower 32 bits and the 16 above them): 0 at the start of the console, and what the timebase
said before when it wakes from a sleep. The event masks (`+0x1048`, `+0x1050`) are storage. Nothing is traced, which is
what the status (`+0x84`) says before a sleep. Two banks of sixteen registers, at `+0` and at `+0x1000`, take marks for the
trace: writes there go nowhere, and what they read as is not known. The GPU's microkernel writes such marks (`+0x1008`)
for each piece of work, when the driver has given it this page and not plain memory: on a kit in development mode. Every
other offset, another bit of the control included, stops. Tested by `perf_monitor_timebase` and `perf_monitor_marks`.

## Bus errors

`BusErrors` (`src/hw/soc/bus_errors.h`), with `--bus-errors` only: without it an access that nothing answers stops the run.
The registers are those that the kernel's bus error module reads (psp2 `buserror_es3.h`, and the wiki's pages on the memory
system and on Pervasive); what the words of the interconnect mean is from Linux's driver for another chip with the same kind
(`drivers/bus/omap_l3_smx.h`).

Interrupt 32 is raised for an access of the non-secure side, 33 for one of the secure side. The kernel has the secure
world read all of the registers into a record, prints it in a development build, writes a crash dump if one is asked for,
and stays in an endless loop. If the main crossbar's first flag word has bit 0 or 1 (an answer that took too long) it does
not even try to write the dump. All registers have 32 bits; the interconnect's are read as pairs.

| Where | What |
|---|---|
| `0xE3110D80`, `0xE3110D90` | which device has an error in its own words. First word: 0-6 the DMA controllers, 11 and 12 the two scratch memories, 14 and 15 the memory controllers, 17 the PSP's memory, 20 Pervasive, 21 Pervasive2, 22 the performance monitor. Second: 3 the timers, 14 and 15 the debug SDIO's functions 1 and 0 |
| `0xE3110D94` | which bus has one: 0-6 the crossbars (main, center, video, IFTU, VIP, debug, DMA), 8-17 the buses at `0xED000000`, 24-30 those at `0xEE000000` |
| `+0x40` from these | the same for the secure side |
| `0xE3110D00 + 0x40 * side + 0x10 * n`, `+4 +8` | address and attribute for the 128-bit and the 32-bit scratch memory, the PSP's memory and Pervasive2 |
| `+0x110 +0x114`, `+0x118 +0x11C` of a DMA controller (`+0x810` on in number 4) | address and attribute, first the non-secure pair |
| `0xE3100130` on | secure attribute and address, then the other side's |
| `+0xC000 +0xC008`, `+0x83A0 +0x83A8` of a memory controller | attribute and address, non-secure and secure |
| `0xE50D10F0`, `0xE20BF000`, `0xE580FFE8` and `0xE581FFE8`, each with three more | those of the performance monitor, the timers and the debug SDIO (there the secure pair is first) |
| `+0x110 + 0x20 * n` of a bus | five flag words of 64 bits. In the first each initiator has three bits: two for an answer that took too long, the third for an error |
| `+0x40000` on (initiators) and `+0x50000` on (targets), `0x400` each | the agents: `+0x28` status, `+0x58` error log, `+0x60` address, 64 bits each |

An attribute has who asked in bits 16-21 (ARM core 0-3: 1-4; DMA controller 0-5: 16-21, 6: 46), a write (1) or a read (2)
in bits 8-10, and in the lowest bits why: 1 for an address with nothing behind it. An agent's log has the command in
bits 0-2, the kind in 24-27 (2: nothing is there), bit 31 if there was another error since, and who asked in its upper half; bit 28
of the status is an initiator's error. A 1 written to a bit of the status or of the log clears it, and with the status the bus's flag goes.

An ARM core or a DMA controller that asks for an address where nothing answers: if a device lies there that has words of
its own, they and its bit are set. Otherwise the main crossbar's port of the ARM (`0xEC040000`), or the port of the DMA controller,
has the error, and its bus's bit is set. The first error of a place is kept. A read gives 0. A DMA transfer ends with an
error ([dmac.md](dmac.md)). What is assumed is in `docs/STANDINS.md`, 321. An error put in during a run of the 3.65
development firmware ends in the kernel's endless loop, with these values in its record.

Tested by `bus_error_registers`, `arm_unanswered_told`, `dmac_unanswered` and `vita_machine_bus_errors`.
