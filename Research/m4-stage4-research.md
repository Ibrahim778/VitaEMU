# Milestone 4 stage 4 research (2026-12-22)

Labels: **seen** = in the stage 2 or stage 3 traces in this folder (or the caller's probe observation);
**psp2** = the reconstruction, not confirmed by a run; **wiki** = `wiki/physical-memory.wiki`; **guess** = my inference.
Nothing was run or built. `P` = `.superpowers/refs/psp2/sys/internal`, `K` = `P/kernel/src`, `BOOT` = `K/kernel_boot_loader/skbl/boot.c`.

## Summary

- Stage 4 needs one new thing: DRAM at `0x60000000-0x7FFFFFFF` for the default console. `--dip 32` already meets the goal.
- `0x110` onward is after `0xA9` and belongs to the next milestone (NSKBL opening the eMMC).

## A. 0x77F00000

- **What (psp2).** It is the physical page table for the upper 512 MiB of main DRAM. NSKBL's boot code gives it the fixed
  address `0x77F00000`, size `0x80000` (`BOOT:1248-1254`) and maps it (`BOOT:1318`). SceSysmem, inside `SysmemStart`,
  sets up `0x20000` words there: each is read, has its link bits cleared and is written back
  (`K/sysmem/phymem.c:2483-2484`, `:2534`). So `0x77F00000-0x77F7FFFF` is read and written; the initial content does
  not matter to this loop; it must read back afterwards.
- **Seen.** One 32-bit read by core 0 at progress `0xA7`, pc `0x5100D258`, then the stop. Matching it to that loop is a **guess**
  (not disassembled), but address, width and phase fit.
- **Selector (psp2).** DIP switch 210 (`SCE_DIPSW_ENABLE_TOOL_PHYMEMPART`, `P/include/kernel/sysmem/dipsw.h:62`).
  It is among the default switches SKBL adds for product code `0x0101` with word 1 zero (`BOOT:451`,
  `docs/boot/kbl-param.md`). Then, if product code `& 0xFEFF` is 1 and switch 203 is off, SKBL decides it again
  (`BOOT:466-512`): cleared if switch 159 is off (the `--dip 32` console); with 159 on, set or cleared by the SoC
  revision word (`BOOT:481-491`; the model's `0x42` sets it). Neither the DDR part nor the boot parameters' DRAM size
  is consulted; I found no kernel or boot loader reader of that size.
- **Range expected (psp2).** With 210 on, NSKBL describes main memory as `0x40200000` + `0x3FE00000`, up to `0x7FFFFFFF`
  (`BOOT:1074-1075`), else up to `0x5FFFFFFF`. A tool partition is `0x70000000-0x77FFFFFF` (`phymem.c:2598`) and the
  table is its last MiB; NSKBL asserts that the allocator returns exactly that address (`phymem.c:2631`).
- **What it is.** Real DRAM, not an alias: **psp2** treats `0x40000000-0x7FFFFFFF` as one LPDDR2 range
  (`K/sysmem/sysmem.c:480`), **wiki** lists `0x60000000-0x7FFFFFFF` as a development kit's extra 512 MiB.

### 0x60000000 or 0x80000000? Both.

- `0x60000000` is the top half of the **main** memory, behind controller 0 (`0xE6000000`). **wiki** labels it the main
  ("TOP") part; **psp2** as above.
- `0x80000000` is the memory behind the **second** controller (`0xE5880000`), on the debug bus. **Seen** (stage 2 trace):
  SKBL programs `0xE5880000`, and points the LPDDR1 firewall at `0xE5880000`'s registers and the LPDDR0 firewall at
  `0xE6000000`'s. **psp2**: SKBL writes one test word to `0x80000000` (`BOOT:427`); NSKBL lists `0x80000000` as a third
  memory area on every console, so that entry proves nothing about size (`BOOT:1080-1081`).
- **Second controller's size.** **Seen**: SKBL drives two channels only (commands at `+0x8000` and `+0x8008`, both
  ready in the status). Its configuration word and the one timing word that tells the geometries apart match the
  second_loader table entry for density 5 on two channels (**psp2** `security/second_loader/ddrc.c:40-190`, `:281-300`),
  except for one digit of the configuration word: that is 2 x 256 MiB = **512 MiB** (**guess** from the match).
- **wiki** contradicts itself: one table gives `0x60000000` 1 GiB, another 512 MiB; the controller rows call each a
  256 MiB bank with a question mark. The 512 MiB-each reading agrees with psp2; the other figures do not.

### The size the emulated console reports does not match its layout

- The model DRAM part (mode register 8 = `0x10`) is 512 MiB, so second_loader reports `0x20000000` in KBL Param +0x64
  (**psp2** `security/second_loader/kbl_param.c:121-125`; the value itself is not seen), while the kernel takes the 1 GiB
  layout from the switch, without looking at that value. `kbl-param.md` gives `0x40000000` for a kit.
- The trace cannot tell the real size: the size it shows is whatever the model answers. A kit of 1 GiB would be vendor 1,
  density 5 on four channels, which second_loader accepts (**psp2** `security/second_loader/ddrc.c:281-295`).
- **Decision to make.**
  - (1) Map RAM at `0x60000000-0x7FFFFFFF` only. Smallest; boot parameters stay wrong for a kit.
  - (2) Change the part to density 5 (mode register 8 = `0x14`, **guess** for the byte) with 1 GiB. Faithful; changes
    second_loader's DDR table, KBL Param +0x64, keyring slot `0x513` (`kbl_param.c:126`) and the pinned counts. Needs a run.
  - Physical size belongs to the console (product code), not to the switches: `--dip 32` is the same hardware.
- Host cost: `Ram` is a zero-filled vector, so 1 GiB is committed per machine; tests make many. Consider lazy allocation.

## B. Pervasive +0x110

- **psp2.** `sdifConfig[0]` in the misc block, bits 8-10, the word for SDIF port 0 (the eMMC)
  (`P/include/driver/pervasive_regs.h:170`, `:220`). Plain write followed by a barrier, no read-back
  (`P/driver/src/lowio/pervasive_clock.c:443`). `0x200` matches **seen**. What value 2 in that field selects: not found
  (bus width or signalling is a guess).
- The path is taken because bits 8-16 of the SoC revision are zero (`sdif.c:419-421`); other revisions set the SDIF
  mode word instead.
- The function is `_sceSdifReset(port 0, flags 3)` (`P/driver/src/sdif/sdif.c:409`). Order, **psp2**, matching the probe
  (**seen**):
  1. write `+0x110`;
  2. set SDIF0 reset `+0x10A0` (read, write, read back);
  3. monitor call (below), which sends secure_kernel `0xE01`: `+0x1190` pulse and `0xE0070000/8/14`
     (`docs/boot/secure-kernel.md:83`; all already modelled on the Cmep side);
  4. release reset `+0x10A0`, open gate `+0x20A0`;
  5. set bit 0 of `+0x124`;
  6. write 1 to host register `0x2F`, poll until it reads 0.
- The endless poll of `0xE0B0002F` is a **probe artefact**: `m4-stage3-probe.patch` answers unknown addresses with
  storage, so the 1 reads back. The real `Sdif` model reads 0 there, but it is on the Cmep's bus only.
- **Also in the same init (psp2), ports 1 and 2** (`sceSdifInit` loops three ports; bases `0xE0C00000`, `0xE0C10000`,
  `P/driver/src/sdif/sdif_regs.h:13`):
  - `+0x114` may get 0 or `0x200`, and `+0x118` may get 0, depending on a product test (`sdif.c:424-432`; which branch
    these consoles take was not found; on the other branch port 2 gets no write);
  - reset `+0x10A4`, `+0x10A8`; gates `+0x20A4`, `+0x20A8` (none in the model's list); `+0x124` bits 1 and 2;
  - no monitor call for these; reset poll, then present state `0x24` until bit 17 is set: ports 0 and 2 wait for ever,
    port 1 gives up after about 100 reads.

## C. Default console between 0x77F00000 and 0xA9

No new device expected (**guess**, from psp2 and the `--dip 32` trace):
- the page table loop (RAM);
- PL310 line invalidates (`0x1A002770`, sync `0x730`) at `0xA7`, as the other console makes (**seen** there; the default
  one stops before them, which fits `PhyMemStart` running early in `SysmemStart`);
- UART 1 output (modelled);
- `0xA8`; module manager and exception manager starts are memory and CPU registers only (**psp2**
  `K/modulemgr/modulemgr.c:805`, `K/excpmgr/excpmgr.c:463`); CP14 debug registers are only touched on exception entry;
- non-secure GIC set-up and SMC `0x101` (its secure handler has a separate switch-210 range check, never run yet,
  `K/intrmgr/tzs/intrmgr.c:84-90`; the shared block comes from the low kernel partition, so it should pass);
- one read of `0x1A001804` (**seen** on the other console); `0xA9`.
- Memory-only differences (**psp2**): tool partitions; a user physical-address mapping of `0x80000000` (512 MiB) at VA
  `0xC0000000` (`K/sysmem/address_space.c:1600`, `:1734`), table work with no access.
Afterwards it should stop at `+0x110` like the other one (**guess**).

## D. Before and after 0xA9

| When | Accesses | Status |
|---|---|---|
| `0xA1` to `0xA9` | GPO; pervasive reads and `+0x3010`; UART; PL310; GIC; SMC `0x103`, `0x101` | **seen** and modelled (`--dip 32`) |
| default only, `0xA7` | `0x77F00000-0x77F7FFFF` | **the one thing to add** |
| after `0xA9` | `+0x110`, SDIF reset, SMC `0x13C`, ports 1 and 2, MMC init, os0 reads | next milestone |

Each core shows `0xA9` and then enters `KblArchive`, where core 0 takes a lock and does the storage work
(**psp2** `K/kernel_boot_loader/nskbl/kbl_main.c:164-166`, `archive_ns.c:218-227`). All four having shown `0xA9` before
core 0's `+0x110` is **seen**, but nothing in the source forces that order, so tests should count codes, not order.

## E. Monitor calls and the interrupt controller

The calls are **seen** (the secure side's GIC priority mask going `0x78` then `0xF8`; cores 1-3 make none); matching
them to the numbers and purposes is **psp2**.

| r12 | From | Trace bucket | Core | Purpose (psp2) | State |
|---|---|---|---|---|---|
| `0x103` | NSKBL early | `0xA1` | 0 | unmap the boot loader | **seen**, both consoles |
| `0x101` | interrupt manager | `0xA8` | 0 | hand over shared memory (`K/intrmgr/intrmgr.c:1037`) | **seen**, `--dip 32` only |
| `0x13C` | SDIF reset, argument 3 | `0xA9` | 0 | run a secure_kernel service (`P/driver/src/smsc_proxy/smsc_proxy.c:867`) | **seen**, `--dip 32`; returns |

- GIC, non-secure (**seen**): CPU interface control 0 then 1, distributor control 0 then 1, type read, clear-enable
  all, on every core. The model has banked views (`src/hw/arm/gic.cpp`, tests `gic_views`, `gic_sgi`). Nothing missing
  found before `0xA9`.
- Not exercised by real firmware yet: an interrupt taken in the non-secure world (NSKBL unmasks IRQs), FIQ from
  non-secure to Monitor, an SGI (SGI 4 is registered for the secure world's replies, `smsc_proxy.c:375`, but no
  software-generated interrupt register is written in either trace). NSKBL's SDIF build polls and registers no handlers.
- The exception and interrupt entry code also uses CP14 (TEEHBR, DBGDSCR, breakpoint and watchpoint registers:
  `K/excpmgr/excpmgr_initial.S:86-124`, `K/intrmgr/intrmgr_asm.S:444-693`). It runs only when something is taken.
  `cortex-a9.md` lists no debug register, so treat the debug ones as untested.

## psp2 and the traces

No new disagreement from `0xA1` to `+0x110`. The known one remains (DDR `+0x94`). The order inside the `0xA9` bucket
agrees where the aggregated trace can show order.

## What to add

Stage 4:

| Item | Expected behaviour |
|---|---|
| RAM `0x60000000-0x7FFFFFFF` (first use `0x77F00000-0x77F7FFFF`) | storage, 32-bit read-modify-write; on the shared `dram` object, so both buses and every core see it |
| STANDINS: new row for it | present because the console is a kit, not because a controller reported it (option 1) |
| Tests and docs | the three "stops at `0x77F00000`" expectations change (`skbl_reaches_a7`, `run_command_real_to_a7`, `kernel-boot-loader.md`) |

STANDINS row 71 (second bank, `0x80000000`, 16 MiB): the address stands; no change needed for stage 4. Before `0xA9`
only SKBL's one word is expected there (**psp2**); NSKBL only keeps bitmaps and mappings for it. The 16 MiB is still a
stand-in, and the row's text should say the sources put the bank at 512 MiB: the controller settings above, **psp2**
`K/sysmem/phymem_low.c:550` and on, and **wiki** (which adds a further, disabled 512 MiB at `0xA0000000`).

Next milestone:

| Item | Expected behaviour |
|---|---|
| pervasive `+0x110`, `+0x114`, `+0x118` | storage (no read-back by the writer) |
| pervasive `+0x10A4`, `+0x10A8`, `+0x20A4`, `+0x20A8` | storage with read-back |
| SDIF0 `0xE0B00000` on the ARM's bus | the existing `Sdif`; reset reads 0; card state shared with the Cmep's use |
| SDIF1 `0xE0C00000`, SDIF2 `0xE0C10000` | empty hosts: reset self-clears, present state bit 17 set, enables and status stored |

SDIF DMA resolves through the Cmep's bus: fine for DRAM buffers, not for ARM-only RAM.

## Runs I would like

1. Default console with main DRAM at 1 GiB (RAM mapping only): expect `0xA9` on all four cores, then `+0x110`. Note any
   other stop, and that writes end at `0x77F7FFFF`.
2. Selector check on today's build: `--dip 32 --dip 159` should stop at `0x77F00000`; `--dip 32 --dip 210` should not
   (SKBL clears 210 with 159 off), while `--dip 32 --dip 203 --dip 210` should (210 alone, not decided again).
3. Only for option 2: mode register 8 changed to density 5. Does second_loader still reach the release, with any
   unmodelled DDR offset? Then KBL Param +0x64 = `0x40000000`, and run 1 again.
4. Optional, next milestone: `--dip 32` with `+0x110` as storage and `Sdif` on the ARM's bus, to find the next stop.

## Not found

- The meaning of pervasive `+0x110` value `0x200`.
- Which branch writes `+0x114` / `+0x118` on these consoles.
- Hardware evidence (a mode register read) for the second bank's size: SKBL never asks the part.
- Anything that reads KBL Param +0x64 in the boot loaders or the memory manager.
- The instruction at pc `0x5100D258`.
