# The PSP side of the Vita: the Allegrex core and what is around it

Date: 2026-12-23. Status: proposed. Nothing here is built and nothing has run. Plan: `allegrex-plan.md`.

Marks: **[fw]** seen by a script in the user's own 3.65 files (addresses, counts, names). **[src]** the reconstruction in psp2
does exactly this (file and line given); it is not Sony's text and can be wrong. **[wiki]** the henkaku wiki in `Research/wiki`.
**[sum]** follows from several of these places. **[psp]** general public knowledge about the PSP, written from memory and not
checked in this work; each such item needs a test or a second source before it is relied on. **[guess]** ours.

| Name | File |
|---|---|
| `C`, `CR`, `CH` | psp2 `sys/internal/kernel/src/compat/compat.c`, `sys/internal/include/driver/compat_regs.h`, `compat.h` |
| `SM` | psp2 `security/sm/compat_sm/compat_sm.cpp` |
| `G`, `GR`, `PT` | psp2 `sys/internal/secure/driver_tzs/grab.c`, `include/driver/grab_regs.h`, `driver_tzs/pervasive_tzs.c` |
| `CD` | psp2 `NGP/kermit/src/kernel/compat_diag/` |
| `BR`, `IPL`, `K/` | `sys661/bootrom/`, `sys661/ipl/`, `sys661/kernel/src/` |
| `HW` | `sys661/kernel/include/common/hardware.h` |
| `PE/` | `compat/pspemu/` |

`sys661/` and `compat/` are named in psp2's README but are not in the checkout. They were already on this PC as git objects
(`.superpowers/refs/psp2-git`) and were exported to `.superpowers/x/compat/ref`; nothing was downloaded.

"Kermit" means two things: the whole SoC (ARM side, wiki), and the call interface between ARM and Allegrex (PSP side). Here it is the second.

## Intent

The Vita has a PSP inside: a MIPS core, 2 MiB of its video RAM, the PSP's graphics engine, its display controller, DMA, timers and
KIRK. The rest (sound, Media Engine, storage, controller, network) is a program on the ARM that answers calls. After this work the hardware part exists in VitaEMU.

**Recommendation.** An own interpreter for the Allegrex, with decoded blocks kept, then an own x64 translator behind the same interface *when a
measurement asks for it*. An own model of the graphics engine that draws with the host threads we have. Own test programs, started directly on a bench, are the
first thing to show. Not Unicorn's MIPS (section 6).

**What this buys without a game: a tested core and our own pictures. No program of Sony's becomes visible.** Section 5 is plain about it. The user should
decide with that in mind: the VIP and the rest of the home screen give more to look at for the same work.

## 1. From "start" to the first PSP instruction

### On the ARM

| Step | What | Shown by |
|---|---|---|
| 1 | The app NPXS10028 waits for an event with a title, decides PSP, PS1 or PocketStation, opens the title's PBP | `PE/main.c` up to 1013, 1635 |
| 2 | 64 MiB of address space: 32 + 16 + 16 MiB of physical memory in the video RAM; the middle 16 MiB is a "hole" that is given back | C:1244-1332 |
| 3 | A frame buffer of 1 MiB, then the memory is zeroed. The title's data go to main+0x01FF0000 (PSP 0x89FF0000), settings to main+0x003FF000 | `PE/main.c`:1357-1398, `host_common.h`:75-81 |
| 4 | `sceCompatInitEx`: four windows are set (below) | C:443-464, 722-821 |
| 5 | `vs0:app/NPXS10028/pcff.skprx` to main+0x3000000, `os0:kd/pcbc.skprx` to main+0x600000; both are SELFs that the usual loader decrypts | C:722-821 |
| 6 | A random word to main+0x3FFF00. Compat clock 333 MHz | C:804 |
| 7 | Monitor call 0x11E, operation 1: core powered, still in reset | G:214-223, PT:160-180 |
| 8 | Secure module `compat_sm`, command 0x10006: boot ROM and challenge into the shared SRAM | SM:307-351 |
| 9 | The app's answering threads start | `PE/main.c`:1528-1575 |
| 10 | `sceCompatStart`: activation data and licence (section 5), then monitor call 0x11E operation 2: **reset let go**, then the LCD DMA | C:355-427, PT:182-188 |
| 11 | `sceCompatWaitSpecialRequest(1)`: the handshake with the PSP's boot program | C:1016-1084 |
| 12 | 60 times a second the app writes the controller into the shared SRAM | `PE/main.c`:1734-1758 |

### Power, clock, reset (pervasive, 0xE3100000)

| Offset | What | Value |
|---|---|---|
| 0x1020, 0x2020 | Allegrex reset, clock gate (gate: bits 0-1) | PT:160-204; wiki pervasive |
| 0x02FC | "hold" while the clock changes | 1 then 0 |
| 0x30A0, 0x30C0 | core clock on, bus clock on | 1, 1; 0 at stop |
| 0x31E0 | low byte 0x0A (operation 1, mode 0) or 0x0F (mode 1); **the app uses mode 1 unless a title flag forbids it** (`PE/main.c`:1522) | meaning unknown |
| 0x30C4 | compat and GPU crossbar clock: 0 = 333 MHz, 2 = 222 MHz | wiki pervasive "Compat/GpuXbar Clock" |

`0x02FC`, `0x1020`, `0x2020` and `0x30A0` are not known to our `Pervasive` today; the others are plain storage.

### Address translation, 0xE8300000 (secure page) and 0xE8301000

| Offset | What | Shown by |
|---|---|---|
| secure +0x120, 124 … 13C | bank n: physical address \| 1. **PSP physical 0x08000000 + n × 16 MiB** goes there | GR:32, G:119-153, [sum] with the boot table at 0x0B000000 |
| +0x200, 0x204 | stop reads, writes of a port: 0x0C0 the PSP's two, 0xF00 the GPU's | GR:18-20, 35-40 |
| +0x208, 0x20C | transfers on their way | we read 0 already |

The app sets bank 0 = main, 1 = main+16 MiB, **2 = main+16 MiB again**, 3 = main+48 MiB (C:443-464). So a PSP program sees 32 MiB of its own, a mirror, and
the last 16 MiB: `pcff` at 0x0B000000 and work areas above 0x0BD00000. Allowed targets are the video RAM 0x20000000-0x2FFFFFFF and high DRAM (G:119-147). At stop all banks become 0.

### The secure module

| Command | What it does | Shown by |
|---|---|---|
| 0x10006 | Checks the kind of console (section 5). 0xE8000004 = 4. Clears the SRAM at 0xE8100000, puts its own 4 KiB boot ROM there, 64 bytes of challenge at 0xFC0, a boot word at 0xFBC (0: cold start). 0xE8000004 = 0. On failure: SRAM cleared, 10 written | SM:255-270, 307-351 |
| 0x30006 | 0xE8000004 = 4; compares SRAM 0xFC0-0xFFF with the answer it expects; then 10 | SM:207-235, 273-297 |

0xE8000004 is a word of the SonyRegbus: two 2-bit access modes (GR:57-60). [sum] It says who may use the SRAM, it is no reset: 4 = the reset value,
0 while only the PSP is to use it, 10 when the non-secure ARM may. **We keep the word and enforce the mode only as far as it is known.**
[fw] `compat_sm.elf` in 3.65 names 0xE8000004, 0xE8100000 and offset 0xFBC (at 0x80B2A4, 0x80B2E6, 0x80B51A); `compat.skprx` names 0xE5070000, 0xE5071000 and 0xE8100000.

### On the PSP

1. **Boot ROM**, reset address 0xBFC00000 = the shared SRAM. Reads 0xBC100000 (0 on this core), clears both caches, copies its second part to the scratchpad 0x00010000, sets bit 1
   of 0xBC10004C and executes `halt`: the core resets itself and comes back at 0xBFC00000, where a jump to the second part now lies (`BR/start.S`).
2. **Second part:** starts KIRK (0xBC100050 bit 7, 0xBC10004C bit 10), copies 4 KiB of `pcbc` from 0xA8600000, XORs its first 64 bytes with the challenge, **KIRK command 1**, puts the result back,
   **command 1 again**, jumps to 0x88600000 (`BR/bootrom.c`). The version field `0xBC100040 & 0xFF000000` must be 0xF0000000.
3. **IPL:** clears the memory protection at 0xBC000000-44, answers the challenge at 0xBFC00FC0 and writes 1 to 0xABD78000; the ARM checks it through 0x30006 and answers 2, then 3, then 0 (`IPL/boot_main.c`:103-125; C:1025-1083).
4. Reads the file table at **0x8B000000** (the head of `pcff`: name, address, size), unpacks `pspbtcnf.bin`, `sysmem`, `loadcore` and what the mode at 0x89FF0004 asks for (7 PSP, 4 PS1: `host_common.h`:110-111; `IPL/boot_config.c`:142).
   Every module is decrypted: KIRK commands 7, 1, 11 and 8.
5. The kernel (it calls itself PSP 6.61) starts; `init` loads the title.

## 2. The calls between the two sides

One block of 32 lines, seen from both sides. [sum of C:107-115, 282-319 and `K/kermit/kermit.c`] **Line n is ARM interrupt 64 + n in one direction and PSP line n in the other.**

| ARM, 0xE5070000 | PSP, 0xBC300030-50 |
|---|---|
| +4n: raise line n to the PSP (CR:21-26) | +0x30: pending; ones written clear. +0x38: enabled |
| +0x80+4n: let line n through; always written before a raise (C:259-265) | +0x40, 0x48: mode, 2 bits each; +0x44, 0x4C: priority |
| | +0x50: **a bit that goes 0 → 1 raises ARM interrupt 64 + n** |

PSP lines come together as PSP interrupt 31 (`K/kermit/kermit.c`). ARM interrupts 68-74 are edge, priority 160.

| Line | ARM → PSP | PSP → ARM |
|---|---|---|
| 4, 5, 6 | "call taken" | a call on pipe 0, 1, 2 |
| 7, 8, 9 | "answer ready" | a virtual interrupt answered |
| 10 | "the ARM's display is at line 550" | "tell me when" |
| 16 + n | virtual interrupt n: microphone, USB, suspend … | |

Pipe 1 is sound (mode 5), pipe 2 the Media Engine (mode 6), pipe 0 all else. A call: a request in memory, the pair {mode << 16 \| command, address} at SRAM 0x800 + 8 × pipe, line 4 + pipe;
the answer, 32 bytes, at 0x840 (C:282-319, CH:64-94). Modes 1-13: `K/../include/kermit.h`:92-106. The SRAM is 4 KiB: 0xE8100000 = PSP 0xBFC00000; its layout after boot is CH:64-94.

**This is all software.** The hardware is the lines, the SRAM and shared memory. We build only those.

## 3. The PSP hardware that is there

| PSP address | What | On the Vita | Shown by |
|---|---|---|---|
| 0x00010000, 16 KiB | scratchpad | real | wiki psp-emulator; `BR` |
| 0x04000000, 2 MiB | video RAM, on-chip | real: **ARM 0x1C000000**, "Tachyon-eDRAM" in the wiki | wiki pervasive; CR:16-19. 4 MiB is refused: `K/ge/ge.c`:1437-1443 |
| 0x08000000-0x0BFFFFFF | main memory | real, through the four banks | section 1 |
| 0xBC000000 | memory protection, 8 KiB steps | real | IPL; `K/sysmem` (45 uses) |
| 0xBC100000 | system control: resets, clocks, version | real | `K/kermit_lowio/sysreg.c` |
| 0xBC200000 | clock dividers of CPU and bus | real | `sysreg.c`:1061-1124 |
| 0xBC300000 | interrupt controller; +0x30… the lines | real | `K/interruptman/start.S`:110-215 |
| 0xBC500000 | 4 timers | real | `K/systimer/systimer.c`:61-98 |
| 0xBC800000 | DMACplus: channel 0 feeds the display, channel 4 copies memory | real; **channels 1-3 are calls** to the ARM | `K/kermit_lowio/dmacplus.c`:374-566, 1012-1267; `PE/remote_dmacplus.c`:78-108 |
| 0xBC900000, 0xBCA00000 | 2 general DMA controllers, 8 channels each | real | `K/dmacman/dmacman.c`:119-168 |
| 0xBD000000 | memory controller; +4 is the write barrier | real | `ddr.c`, `BR` |
| 0xBD400000, 0xBD500000 | **GE, the graphics engine**, and its video RAM's control | **real** | below |
| 0xBDE00000 | KIRK | real | `BR`, `K/memlmd/memlmd.c`:12-22 |
| 0xBE140000 | LCDC, display timing | real | `K/kermit_lowio/lcdc.c` |
| 0xBE700000 | a fine timer for the display | used only by later chip versions | `lcdc.c`:127-159, 196, 202 |
| ME, 0xBD100000 NAND, 0xBD200000 card, UMD, I2C, GPIO, USB, codec | | **not used**: calls instead | below |

**The Media Engine is not used.** Its driver only makes calls (mode 6, commands 0xC5E-0xC60: `K/kermit_me_wrapper_2/kermit_me_wrapper_2.c`:830-1032, 1195-1204). The code that would start a real one is still in the source, but `pcff` holds no Media Engine image. [fw]
The ARM has 4 MiB as its memory and decodes with Vita libraries (`PE/remote_me*.c`, `me_edram.c`). Whether a second core sleeps in the chip is unknown and does not matter.

**Graphics are drawn by hardware, not by the ARM or the SGX.** [sum] (a) `ge.prx` starts lists by writing 0xBD400108/10C/100 and takes interrupt 25, without a call; (b) the emulator app has a service for every other device and none for graphics;
it even lowers the SGX to 41 MHz (`PE/main.c`:1526); (c) the factory test `CD` shows a 3D model with no app at all; (d) the ARM fetches finished pictures with the LCD DMA. The app and SGX scale the 480x272 picture and draw menus over it.

**The picture's way.** LCDC and DMACplus channel 0 read the picture (address 0xBC800100, format 0xBC800104, width 108, stride 10C, control 110 bit 0) and "display" it. The ARM's **LCD DMA at 0xE5071000** catches it into a 480x272 buffer, stride 2048, which the IFTU shows doubled. Values the driver writes, C:404-424:
+0x24 = 0xFF0000, +0x28 = 0, +0xC0 = 0, +0x34 = 480, +0x3C = 272, +0x38 = 0x40 = 0x78 = 0x84 = 0, +0x4C address, +0x50 = 2048, +0x94 = 2 (format), +0x98 = 1, +0xC0 = 0x1000000 start, +0x04 = 1. Status +0x30 bits 0-1 busy. Stop: C:1407-1430.
The PSP's display is brought in step with the Vita's by line 10: the PSP switches its LCDC off, asks, waits for the answer and switches it on (`kermit.c`:130-155; C:217-267). After that both run at 59.94 Hz by themselves (525 × 286 at 9 MHz: `lcdc.c`:89).

### Interrupts of the PSP

15-18 timers, 19 the system time (not, as first written here, the core's own Count/Compare), 21 DMACplus, 22-23 DMA, 24 KIRK, 25 GE, 30 vertical blank, 31 the lines from the ARM (`include/interruptman.h`). Controller: pending at +0x00, +0x10, +0x20 and enabled at +0x08, +0x18, +0x28; the third pair holds four
sources the second leaves out: its bits 0-1 are interrupts 38-39, its bits 2-3 are 46-47, and those bits are zero in the second word (`start.S`:110-320, 742-756, 1293-1357).

### GE registers

`HW`:110-219: 0xBD400000 reset (bit 0), +0x008 video RAM size in KiB, +0x100 run (bit 0), branch result (bit 1), call depth (bits 8-9), +0x108 list, +0x10C stall, +0x110/114 return addresses, +0x118/11C vertex and index address, +0x120-128 origins, +0x304 interrupts pending, +0x308 enabled, +0x30C, +0x310,
+0x400 video RAM size, +0x800 the last value of each of the 256 commands, +0xC00 matrices. Interrupt causes: 1 SIGNAL, 2 END, 4 FINISH, 8 error. About 200 commands are named in `include/ge_cmds.h`: vertices of any type, bones, curves, patches, 4 lights, 8 texture levels, palettes, S3 compression, blending, depth, stencil, fog, dither, block copy.
**Names and numbers are known; how each unit rounds is [psp] or [guess].**

## 4. The core

333 MHz, little-endian, in order, no TLB. [psp] unless marked.

| Part | What is known |
|---|---|
| Integer | MIPS II with branch-likely; `movz movn`, `rotr rotrv`, `clz clo`, `min max`, `madd(u) msub(u)`, `ext ins`, `seb seh`, `wsbh wsbw`, `bitrev`. [src] all used by the kernel. `clz clo madd msub min max` have encodings of their own, **not** those of MIPS32 |
| Special | `mfic mtic` (the lowest bit of Status; the first version had a switch of its own here, with which the kernel's idle thread never lets an interrupt in), `halt` = 0x70000000 [src `BR/start.S`], `mfdr mtdr dret`, `syscall`, `ll sc` |
| Delay slots | after branches; loads have an interlock |
| Address space | segments of MIPS I: top 3 bits off = physical; 0x40000000 is an uncached user mirror |
| COP0 state | 9 Count, 11 Compare, 12 Status, 13 Cause, 14 EPC, 15, 16 Config (cache sizes), 21 syscall number, 22 CPU number, 24, **25 exception vector**, 28, 29 tags, 30 ErrorEPC. [src] by use in `sys661` |
| COP0 control | 32 plain words through `cfc0 ctc0`: the kernel keeps saved registers, stacks and tables there (`include/common/cop0.h`) |
| Exceptions | to the address in $25; NMI and reset to 0xBFC00000 (`K/exceptionman/excep.S`) |
| FPU | single precision only, 32 registers, one condition; `cvt.w.s`, `round`, `trunc`, `ceil`, `floor` |
| VFPU | COP2: 128 registers seen as single, pair, triple, quad, rows, columns, transposed; prefixes for source and target; compare flags; about 130 operations incl. matrix, `vfim`, half floats, colours, sine and root functions, random numbers |
| Caches | 16 KiB + 16 KiB, 64-byte lines; `cache` operations 0x00-0x1E as used by the kernel |

**Caches.** We model none: memory is always up to date for both sides. The risk is a program that relies on a stale or a locked line ("create dirty exclusive", 0x18, used 30 times by the kernel as a speed trick, is harmless). `cache` operations on code tell the block store to drop a line. [guess]

**Exactness.** VFPU functions (`vsin`, `vrsq`, `vrcp`, `vexp2`, `vlog2`, `vasin`, `vsqrt`) are tables in hardware. Published results exist but we have none here and no console to measure. First version: correct rounding from double precision, one row in STANDINS. Games that compare bits (replays, collision) can go wrong.

## 5. What can be shown without a game

Checked, by names and structure only. `pcff.elf` holds **187 files: 143 `~PSP` modules, all encrypted, and 44 data files** (fonts, icons, certificates). [fw] Module kinds: 71 kernel modules of tag 4C94A1F0, 71 of tag 457B9AF0, one of tag 457B90F0.

| Candidate | Answer |
|---|---|
| A PSP home screen or settings in flash0 | **No.** There is no `vshmain`; `/vsh/module` holds only helpers a game calls: save data, keyboard, network, store, messages |
| The PS1 emulator (`pops_01g`) alone | No. It is a module of the PSP kernel and needs a disc image. Its rebuilt PS1 start-up shell runs inside it |
| The app's bubble without a title | No. The app waits for a title event and closes on error; its own pictures are ARM/SGX, not PSP |
| The factory test with its own 3D demo | Not in 3.65; it is a module of firmware 1.000. Its demo must not be copied |
| **Our own program, started directly** | **Yes**, on the bench |

### Is an own program accepted?

**Not by Sony's software.** `loadcore` accepts, for the ways the app starts a PSP title (types 0x123 and 0x124: `host_common.h`:107-108), only a file that KIRK decrypted (`K/loadcore/loadelf.c`:403-434; a rebuilt file with open points of its own, so [src] at best). A plain ELF passes for type 0x122 with a flag on a PSP in "tool mode", which the app never asks for.
Before that the ARM wants a licence file (C:374-378). To make a file that passes we would have to sign with published PSP keys: that is forging, and we do not do it. We do not patch `loadcore` or the app either.
**What is right:** a bench that puts our own program into PSP memory and lets the core go. That uses the real core, GE, LCDC and LCD DMA, and no Sony software. It is a test bench, not a way a real Vita starts anything, and is to be named so.

### Can Sony's own PSP kernel start?

It needs KIRK's own keys, which are in the chip and in no firmware file. By name, the user's key file has:

| Needed | In the user's key page |
|---|---|
| Key of tag 4C94A1F0 (KIRK 7, code 0x43) and of tag 457B9AF0 (code 0x5B) | yes; also XOR words for the IPL |
| Key of tag 457B90F0 (`hvauth_r`, browser) | no |
| **KIRK command 1 key** | **no** |
| **KIRK command 7 keys, codes 0x43 and 0x5B** | **no** (only 0x80-0x83 and 0xC0-0xC3) |

So **with today's files the boot ends at the boot ROM's first KIRK command**. With these three keys from the user the genuine chain can run to the handshake and into the kernel. We cannot make them, and we leave no way around: a missing key stops the run and says which. Command 8 needs a per-console value we would generate, as for the console's other keys.
Even then nothing shows: the kernel ends at "load the title". The visible proof would be the handshake 1-2-3-0 and calls on the lines.

### Can the app start in the emulated console?

Our console calls itself a development kit (product code 0x0101, `src/console/console.cpp`:86). For it [src]:
- `compat_sm` refuses unless a flag of key slot 0x50A or 0x50B is set (SM:255-270; the flag is "allow compat_sm on DevKit" in wiki kbl-param:204);
- `SceCompat` wants activation data and a valid `.rif`. The only exception is a **test kit, 0x0102** (C:374-378, `sysmem/aimgr.c`:81-84), not a development kit.

A test kit runs unlicensed titles by Sony's design, and making such a console is a setting of ours. But it exists here only to skip a licence check, so **it is the user's decision and not part of this plan**. A game the user owns, dumped with its licence from the user's own console, needs neither.

## 6. The model

### Approaches for the core

| | For | Against |
|---|---|---|
| 1. **Own interpreter with kept decoded blocks** (recommended first) | Same style as MeP and RL78. Repeatable to the instruction. The reference for everything later. About 3,000 lines with the VFPU | Perhaps 100-200 million instructions a second [guess]; a heavy game asks for up to 333 |
| 2. **Own x64 translator behind the same interface** (second, on proof) | Full speed. Allegrex is easy: fixed 32-bit words, no TLB, few modes. Checked against 1 in lockstep | About 3,000 more lines; code that writes x64 is new here. VFPU prefixes make it long |
| 3. Unicorn's MIPS | A translator that exists; already a dependency; GPL-2.0 fits | It lacks the VFPU, the own encodings, COP0's control words, `mfic`, `halt`, the vector in $25. That is most of the work, as patches inside a 31,440-line file. Another two or more targets to build. The ARM patches took 12 files; their rules (counted runs, wake-ups) would be needed again |

**Choice: 1, then 2 when stage 9's measurement asks for it.** Unicorn's MIPS source, which the build has already, is useful once: on the bench, as a second opinion for the common instructions.

### Rules

1. **`Allegrex : Cpu`**, one instruction one cycle at the clock 0xBC200000 selects. A slice ends at the next timed event, a `halt`, a doorbell and a store to a device, like the ARM cores'.
2. **It is one more processor of `VitaMachine`'s loop** on the same host thread: `kAllegrex` after Venezia. Off, it costs one comparison. The app's ARM side mostly waits, so the thread has room. [guess]
3. **`PspBus`** is not the ARM's bus: segments, scratchpad, SRAM, video RAM with its mirrors, four banks, devices. The banks point into `VitaMachine`'s video RAM: one memory, two views. A bank that is 0 or a hole: bus error, run stops.
4. **`Ge`** runs a list as a job at the moment of its start, up to the stall address, and tells its interrupts at a computed later time. Drawing uses `Workers` in tiles, so the result does not depend on their number. The list's end time is a cost per vertex and pixel, one row in STANDINS. Too fast is mostly harmless; a wait for a stall address must work.
5. **The LCD DMA** copies once per LCDC frame, at its vertical blank.
6. **Unknown stops.** An unknown instruction, register, GE command value or vertex type stops the run with its name.
7. **KIRK**: command 1, 4-9, 11, 12-17, by the public description, with keys only from the user's file. Commands other than 1, 7, 8, 11 come when something asks.

### Speed, estimated

[guess] All of it. PSP programs run about 100-250 million instructions a second and sleep the rest. An interpreter with kept blocks does the light half of games at full speed on this PC. 480x272 with 2-3 layers is about 25 million pixels a second: 8 threads draw that easily, also doubled.

### Risks

| Risk | What we do |
|---|---|
| Work without a visible result: no game, no Sony keys | Stages 1-5 end in own pictures. Stop there until the user has a title or keys |
| VFPU and GE details from memory only | Tests from the mathematics; every rule with a row in STANDINS; first real title will find errors |
| The reconstruction is wrong somewhere | Addresses are checked against the 3.65 images where the images can be read; the PSP side cannot be until KIRK works |
| Interpreter too slow | Stage 9 measures first |
| GE quirks (self-textures, video RAM order 0x04600000, clears) | One at a time, as titles show them |
| The app lacks something of the console (sound, camera, dialogs) | Section 5: only tried with a title |

## Out of scope

Titles, licences and forging of any kind. PocketStation (the app has its own ARM7 interpreter). The Media Engine as a core. Network, camera, USB of the PSP. Exact cycle times. Suspend and resume (documented, not built).

## 7. Assumptions to record in STANDINS.md

Numbers to be taken when built; the table ends at 130 today and other work is adding rows.

| Assumption | Stage |
|---|---|
| Every Allegrex instruction takes one cycle of the clock set in 0xBC200000 | 1 |
| No caches; `cache` only drops decoded code | 1 |
| Own encodings and results of the integer, FPU and special instructions, from public knowledge | 1 |
| VFPU functions are correctly rounded, not the hardware's tables; random numbers are ours | 2 |
| 0xE8000004 is the SRAM's access mode: 4, 0, 10 as section 1 says | 3 |
| Banks: n ↔ 0x08000000 + n × 16 MiB; bit 0 = valid | 3 |
| Lines are symmetrical: 64 + n; a raise without "let through" is lost | 3 |
| Pervasive: 0x31E0's 0x0A and 0x0F change nothing; the core starts when reset is let go and the hold is 0 | 3, 7 |
| LCDC: 59.94 Hz from the moment it is switched on; LCD DMA copies at vertical blank; its format 2 is 8-8-8-8 with red lowest | 3 |
| The memory protection at 0xBC000000 is kept but not enforced | 3 |
| GE: the time of a list; rounding, dither and filter; the edge rule | 4 |
| The bench starts a program with no kernel, by our own first state | 5 |
| KIRK: command times; the per-console value of command 8 is generated | 6 |
| Version register 0xBC100040: 0xF0000000 class | 3 |
