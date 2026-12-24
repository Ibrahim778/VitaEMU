# The VIP: normal video decodes with its own firmware

Date: 2026-12-23. Status: approved, being built (`docs/superpowers/plans/2026-12-23-vip.md`). Parent: `2026-12-23-venezia-design.md`.

Marks: **[fw]** the firmware or the ARM driver does exactly this (file and line given). **[elf]** counted in
the 3.65 image by a script. **[sum]** follows from several places in the firmware that fit in no other way we found.
**[guess]** ours to confirm on the bench. Nothing here has run yet.

Short names of files, all below `sys/internal/` of psp2:

| Name | File |
|---|---|
| `F1/`, `F2/` | `driver/src/vipimg/firmware/fw1/`, `.../fw2/` |
| `vip.h` | `driver/src/vipimg/firmware/include/vip.h` |
| `D` | `driver/src/vnz_wrapper/dsp0_debug.c` |
| `PR`, `MR` | `include/driver/pervasive_regs.h`, `mailbox_regs.h` |
| `VC` | `driver/src/avcodec/videocodec/videocodec_init.c` |

In `D` most names are provisional and mislead: a "capture" is a decoder instance, the "debugger" is the
VIP's firmware, a "trace" is an input ring, a "processor" a channel, a "context" an output picture's record, and
"debug points" are how the ARM gives commands. The firmware is not in debug mode; this is its normal way.

## Intent

Without the VIP no ordinary video plays. After this work the image the ARM loads runs on two MeP cores and an
H.264 stream comes out as pictures that the IFTU can show.

**Recommendation: run the firmware on our MeP interpreter, and put one software H.264 decoder of ours behind the
units' registers.** The firmware keeps the parsing order, the picture buffer, the output order, SEI, the reference
lists and the errors. The units keep only their handshakes. Section 5 has the alternatives and the risks.

## 1. Memory, reset and mailbox

### Two firmwares in one image

`vipimg` holds fw1 in its first 0x80000 bytes and fw2 after it. The ARM uses fw1 unless the process configured
otherwise (`storage->count & 15`: D:6447, 12216-12390; set through VC:1598-1637). **fw1 first, fw2 last.** Both drive the
same units (`F1/pu1/units.h:7`), but the ARM talks to them in different ways (`F2/common/runtime.h`).

### Byte order: the one rule to get right

The cores are big-endian on a little-endian 64-bit bus. **A core's access of `size` bytes at `a` is a little-endian
access at `a ^ (8 - size)`**: bytes `^7`, halfwords `^6`, words `^4`. This holds for DRAM and for registers alike. [sum] Seen in:

- the image, stored with every 8 bytes reversed (`driver/src/vipimg/firmware/pack.py:7-13, 82-87`);
- every word the ARM exchanges, at `offset ^ 4` (D:563-565, 2620-2695);
- the locks: cores get `page + 4`, the ARM uses `page + 0` (D:30-31, 630, 732-735 against 2817-2821);
- the mailbox pairs, crossed (`F1/common/debug.c:386`, `boot.S:111-115`, D:3081-3090).

If local RAM and unit RAM are kept in the same order, every DMA is a plain copy of whole 8-byte units.

**One exception.** Bytes that the ARM wrote as a byte stream must be turned round. In PU0's bank 1, 0x1600-0x19FF can
also be seen 0x400 higher with each 8 bytes reversed: `X + 0x400` is `X ^ 7`. [sum] Three places need it:
`F1/pu0/demux.h:271-276` with `demux.c:586-658`; `demux.c:239-280`, where one path stores `7 - i` and the other reads upwards;
`F2/parser0/parser0.c:505-546, 816-873`. After the demultiplexer everything is in the cores' order.

### What the cores see

| Address | What | Shown by |
|---|---|---|
| 0x00000000 | the image again: fw1 needs its first 0x3000 bytes, fw2 all of it | `F1/common/boot.S` |
| 0x00200000 | local RAM bank 0: 4 KB code, vectors from 0x30, data at 0x2000 | `vip.h:15-18` |
| 0x00310000 | the cache's tags; not used if `$ccfg` says there is no cache | `boot.S:29-67` |
| 0x00600000 | local RAM bank 1. PU0: stream buffers, below 0x1E00. PU1: the units' RAM, 64 KB | `F1/pu0/bitstream.h:36-42`, `F1/pu1/units.h:143-169` |
| 0x00800000 | the image; physical = Pervasive2 0x100 (fw2: + 0x80000) | D:4688, 9186 |
| 0x40000000 and up | DRAM as it is; mailbox 0xE3106000, locks 0xE3108000 | `F1/common/runtime.h` |

The DMA and the units also see **the work memory, swizzled**: an address with bits 31-29 = 0 or 1 goes to Pervasive2
0x114 or 0x110 plus

    linear = (a >> 16 & 0x1FF8) | (a << 10 & 0x1FFFE000) | (a & 7)

so bits 19-28 are the column in 8-byte units and bits 3-18 the row of 8 KB. (`F1/pu1/codec.c:13-17`,
`layout.c:4-18`, D:1273-1274; which base belongs to which space: D:6845-6859, 6824-6832 [sum].)

### The ARM's registers

| Register | Use | Shown by |
|---|---|---|
| 0xE3101034, 0xE3102034 | the VIP's reset and clock gate. **0x30 in these two pages is Venezia** | PR:42, 107; `lowio/pervasive.c:439-446, 921-928` |
| 0xE3103030 | the VIP's clock, a level 1-6 for 41, 55, 83, 111, 166, 222 MHz | PR:273; `lowio/pervasive_clock.c:89-94`; D:6861 |
| 0xE3100180 | register access, by a secure monitor call 0x111 | PR:82; `lowio/pervasive.c:770-777` |
| 0xE3110100 | the firmware's physical base | D:4688 |
| 0xE3110110/114, 118/11C | the work memory's bases; controls, 0 | D:6845-6859 |
| 0xE3110120, 200-210 | aperture 0x1D000000, window control, two physical ranges | D:6884-6902 |
| 0xE3110248-26B | protection error logs | PR:409-412 |
| 0xE3110F60-F70 | 1 MB bases by which the IFTU reads the pictures; controls 0; 0x1D000000 | D:6835-6842, 6888-6891 |
| 0xE3108000 + 0x1000 n | eight locks; a read takes: 0 = got it, 1 = somebody has it; writing 0 frees | D:2817-2821, 3056-3069 |
| 0xE3106050/54, D0/D4, 150/154 | mailbox: from the cores, acknowledge, to the cores | MR:9-29 |

In our tree `pervasive.cpp` already keeps 0x34, 0x180, 0x1034, 0x2034 and 0x3030. Missing: the lock page, and the
Pervasive2 words 0x100, 0x110-0x120, 0x200-0x210, 0x248-0x268 and 0xF60-0xF70. An access there stops the run today. The mailbox words
are slots 16 and 17 of `Venezia` (`venezia.h`, `kSlots = 18`), already routed to lines 56 and 57 in `vita_machine.cpp`.
They must become the VIP's: today `Venezia::hold` clears them and `set_ring` wakes Venezia.

### Start and stop

Start (D:6868-6907): install interrupt 56 (fw1; fw2 56 and 57), gate on, register access 0, firmware base, work memory base, ranges,
clock; then prepare the image and **release the reset** (D:676-750, 4749). Both cores begin at 0x00800000 with `$id >> 16` = 0
and 1, take their entry from the image's table, clear the interrupt registers, set `$cfg` bit 4 and write their mailbox word
(`F1/common/boot.S`, `context.S:26-45`). Each then sets its state word to 1. Stop (D:6912-6923): reset held, access 1, clock 0.

A core tells the ARM an event through +0x50; the ARM reads it, and acknowledges at +0xD0 (D:2927-2996). fw1 needs no doorbell
from the ARM for open, close or data: the cores poll shared memory. The ARM rings only for pause, reset and stop (D:753-839).

## 2. What our MeP lacks

**Checked**: every instruction pattern of our table (`mep_insn.inc`, 172 rows) against the code, by recursive descent from the
entries and by a linear sweep of the text. Scripts: `scan2.py`, `scan3.py` (fw1) and `scan9.py` (fw2) in `.superpowers/x/vip`.

| Program | Instructions | Unknown |
|---|---|---|
| fw1 boot | 130 | 0 |
| fw1 PU0, reachable, with its local code | 12,421 | 0 |
| fw1 PU0, whole text swept | 26,612 | 11 halfwords, all in one data table that no code reaches |
| fw1 PU1, reachable (indirect calls not followed) | 6,666 | 0 |
| fw1 PU1, whole text swept | 35,038 | 0 |
| fw2 parser 0 / parser 1 / codec | 4,688 / 5,131 / 17,176 | 0 (three calls into loops that DMA puts in place were not followed) |

**No instruction is missing.** Multiply, divide, bit operations, `ldz`, `min`/`max`, `ssarb`, `cache`, `tas` and the coprocessor are
not used, so byte order touches only load, store and fetch. All control bus accesses have constant numbers, which gives the exact
register lists of section 3. [elf]

What `MepCpu` needs, each as an option the other cores do not set:

1. **Byte order**: `load`, `store` and `fetch` (`mep.cpp`) use `a ^ (8 - size)`.
2. **Configuration values.** `$id` = core << 16. `$ccfg` = 0: the boot skips its cache code. `$opt` = 0: no hi/lo saves. `$rcfg`: bits
   16-22 bank 0's KB, bits 0-7 bank 1's KB, bits 12-15 bank 1's place / 4 KB (`F1/common/dma.c:91-93, 136-147`). The firmware splits a transfer at
   half a bank, so any size that is large enough works; we take 16 KB and 64 KB. [guess]
3. **Vectors.** With `$cfg` bit 4 set they are at 0x200000, else at 0. Each interrupt has its own vector at 0x200030 + 4n
   (`F1/pu0/interrupt.c:8-15`), and the firmware sets only bit 4 (`context.S:33-35`), while our core wants `$cfg` bit 3 for that. Option. [sum]
4. **A hook for control bus registers** outside `MepControlBus`, and registers 0, 1 and 3 as in section 3.
5. **A shortcut for countdown loops.** The cores never sleep in fw1: an idle core spins in `delay`, a loop of `add rn,-1` and `bnez`
   (`F1/common/time.c:15-48`, period 0x200000 ticks). The shortcut takes rn down and the time forward in one step, bounded by the turn's end and
   the next interrupt. The result is the same as running it. fw2 does sleep (`F2/common/command.c:268-281`).

## 3. The registers

Word numbers on the control bus. "Start" means: write it, it reads 0 when done. In our model all units finish at once unless said.

### Both cores (`vip.h:42-125`)

| Register | Meaning, and what the firmware expects |
|---|---|
| 0000 | which interrupt; saved and restored |
| 0001 | acknowledge: written with the interrupt's bit 0 |
| 0002 | enable mask |
| 0003 | edge or level by bit (fw1 sets bits; fw2 writes all but the mailbox) [sum] |
| 0004-0007 | priorities, 4 bits each |
| 0800 | cache control: stored |
| 1000 | DMA: write 1 starts; reads 0 when idle; polled up to 0x3FFFF times by `copyByDma` |
| 1001 | DMA enable |
| 1002 | flags: 1 to local, 2 local side is bank 1, 4 the external side is local too, 0x200 fill, 0x800 list, 0x31000/0x31100/0x31200 with columns |
| 1003-1006 | external; local << 16 + length; two parameters |
| 4000-4003, 4004 | timer on, mode, control, reload; 4004 counts down. fw2 also 4005 (interrupt), 4007 (compare) |
| 4030 | display field; must read 0 (`F1/common/output.c:945-954`) |
| 6000, 6010, 8000 | stream unit and a spare; stored |
| 6800, 6801 | clocks of the units; stored and read back (`F1/pu1/clock.c:7-60`) |

**DMA has a second place** (`F1/common/dma.c:98-134`, `lram.c:39-59`): with one request running, the firmware writes the next into 1002-1006 without starting
it, and starts it by writing 1000 in the first one's interrupt. Each request raises interrupt 0 once. With 1002 bit 0x800, 1004 names a list of
{external, local << 16 + length}. With the column forms, `length` is a count of pieces, parameter 0 the bytes of a piece, and
parameter 1 >> 16 the columns from one piece to the next.

Interrupts (`vip.h:75-84`): 0 DMA, 1 mailbox, 4 timer (fw2), 5 bitstream unit, 6 and 7 the read stream wants half 0 or 1, 9 and 10 the write stream has
filled half 0 or 1, 12 scanner (fw2). 8 and 11 have handlers that only acknowledge.

### PU0: the start code scanner (`F1/pu0/scanner.h`, `pes.c:247-409`, `overlay.c:143-186`)

| Register | Meaning |
|---|---|
| 9000 | 0 then 1 resets |
| 9001 | start; polled (fw2: interrupt 12) |
| 9002 | 2 copy, 0x30 search, 0x32 search and copy. fw2: 5, 7, 0x34 |
| 9003, 9004, 9005 | read, end, write: places in the window 0x202000, taken modulo 0x2000 |
| 9006, 9007, 9008 | stop after a count; pattern; mask |
| 9010 | 1 stopped, 0x10 found three zeros, 0x20 found 00 00 01 |
| 9011 | the match so far. Saved and put back (`pes.c:997-1004`), so a code that lies across two ranges is still found |

After a find, "read" is just behind the three bytes. The firmware takes the next 1 or 4 bytes itself and moves 9003 and 9005 on. At the end of a range
without a find, read = end and no "found" bit is set.

### PU0: the bitstream unit (`F1/pu0/bitstream.h:44-87`, `decoder.c`)

| Register | Written by | Expected back |
|---|---|---|
| 7001 | command: 2 load, 4 read, 5 Exp-Golomb, 6 CABAC start, 0xC flush | polled, at most 2000 times (`decoder.c:16-17, 244-257`) |
| 7001 | 3 slice data (CAVLC) or end, 7 slice data (CABAC), 8 go on, 9 SPS, 0xA PPS, 0xB slice header | interrupt 5 (`decoder.c:2238-2259`) |
| 7002 | 0x7C NAL unit, 0x4C bits as they are | |
| 7003 | | after 9, A, B: not 0 = error (606, 760, 988). After slice data: bits 0-4 bits used of the last word, 0x40 error, bits 5 and up = 1 "more to come" |
| 7010, 7017 | NAL header; length in bits | |
| 7011, 7012, 7014-7016 | CABAC slice set-up, `type << 8 + cabac_init_idc << 6 + QP`, picture width, start (1484-1527) | |
| 7013 | what a slice header needs of SPS and PPS (844-854) | |
| 7018, 7019 | bits to read (0 = 32), or signed; the value | |
| 701A, 701B | | the bits a code took; more data |
| 701C-701F | 1 = this half is full (read) or emptied (write) | |
| 7020, 7021 | read place, in words | last word written, 0x80 = in half 1 |

### PU1: the picture units (`F1/pu1/units.h`)

7n00 enable, 7n01 start (value 2), 7n03 not 0 = failed.

| Unit | Registers the firmware sets | What it waits for or reads |
|---|---|---|
| 5000 prediction | 5001 (1 stop, 2 start), 5002, 5011-5013, 5100 | 5010 not 3; 5001 = 0; 5003 = 0 (`loop.c:107-119, 501-513`) |
| 6200 divider | 6210, 6211, 6201 = 2 | 6201 = 0, 6212, 6213 (`units.h:216-227`) |
| 0 slice | 7010-7019, 701A, 701C-701F; commands 2 slice, 3 a CAVLC macroblock, 4 a CABAC one | 7001 = 0 **within 2000 polls** (`loop.c:200-218`), 7003, **701D: 1 = another follows** (580), 7020 field macroblock, 7040-705F and 7060-706F motion |
| 1 transform | 7110 | 7101 = 0 |
| 2 | 7210 count | 7210 greater than the macroblocks started (`loop.c:183-190`), else it is reset |
| 3 | 7310-731A | 7301 = 0, 7303 = 0 |
| 4 deblocking | 7410-7413, 7415, 7416; command 4 = an MBAFF pair | 7401 = 0 |
| 5 channels | 7510 width; colocated 752x, motion 753x, row above 754x, picture 755x | the address at 7527, 7537, 7547, 7557 |
| 6 lists | 7610-7619 | 7601 = 0; 761A; the finished list 1's first entry, read from unit RAM 0x500 (`macroblocks.c:393-407`) |
| 7 weights | 7710-7712 | 7701 = 0 |
| slots | 6010-601A | the firmware reads back what it wrote |

The HD and MBAFF loops also hold back when 5011 - 701C (mod 256) is 1 to 0x8B (`loop.c:134-143`); both only stored gives 0, which passes.

**The channels** work like this: a start sets the address from X and Y, `base + x * 4 columns + y * stride`, and then moves X on, to the next row after the last
column. It has to: `decodeSlice` starts the picture channel at x - 1 because the first write of a slice is the last macroblock of the one
before (`macroblocks.c:422-457`, `loop.c:541-546`). [sum] The mode and layout registers change this for motion and MBAFF.

Read stream (`F1/pu1/stream.c:141-205`): two halves of 512 bytes at the write place given there; 7019 and 701A = 1 say "full"; the unit
raises 6 or 7 when it has emptied one. Past the slice's end the firmware still says "full", so our unit must stop asking once it has 7018's
count of bits.

## 4. The data

### Known from the firmware

| Data | Where |
|---|---|
| Rings: {lock, base, size, request and state, four cursors {open, place}}; one 8-byte gap | `F1/common/ring.h` |
| Records of 16 bytes: {type << 16 + flags, PTS, DTS, place} | `F1/common/parsed.h:16-105` |
| SPS results, 7 words | `F1/pu1/parameters.c:136-187` |
| PPS results, 2 words | `parameters.c:206-227` |
| Scaling lists: a word of flags, then the deltas, four to a word, all eight lists | `F1/pu1/scaling.c:39-90` |
| Slice header, 8 words, then list 0 changes (32), weights (128), marking (32), list 1 changes (32) as the first word says | `parsed.h:120-191` |
| List change: idc << 29 + value | `parsed.h:130`, `decoder.c:879-892` |
| Reference entry: {flags, address, index; order count; number}; frames take two entries | `units.h:171-190` |
| Scaling matrices in unit RAM: per kind 4x4 Y, Cb, Cr, then 8x8, in raster order | `units.h:304-310` |
| Slice parameters 7010 and position 7011 | `units.h:291-302`, `slice.c:48-50` |
| Coding of slice data records: whole bytes, and for CAVLC the last byte's bits | `decoder.c:1437-1481, 1555-1602`, `F1/pu1/decode.c:674-686` |
| Output packet and picture record | `F1/common/output.h`, `frame.h`, D:569-611 |

A trap: if word 0 bit 31 says there are list changes, the firmware parses them itself with reads 4 and 5, writes the results, and then starts the
header **a second time** (`decoder.c:863-976`). The unit must take that.

### The picture in memory

For each macroblock 4 columns of 8 bytes by 12 rows, 384 bytes. Columns 0 and 2 have the left and right 8 pixels of the even lines, 1 and 3
those of the odd lines (the bottom field, +0x80000). In a column the rows go Y, CbCr, Y. The picture begins 8 columns in and 2 rows down; the
margin repeats the outer lines. Height: 3/4 of the picture's and 4 rows. (`F1/pu1/layout.c:4-12`, `dpb.c:24-41, 614-678`, `loop.c:288-356`, D:2128-2136, 5446.)
The order of the 8 pixels in a column (first pixel at the core's lowest address) is a [guess]; the bench sees only what the IFTU model shows.

### Who writes the picture

**The firmware does, by DMA from unit RAM** (`loop.c:288-467`). Our decoder must therefore put each finished macroblock there first. The slot
is `0x3A00 + 0x500 * (601A)`; from +0x140 it has rows of 16 bytes:

| Macroblock | From +0x140 |
|---|---|
| frame | 12 rows of even lines, 12 of odd |
| field | 24 rows |
| MBAFF pair, frames | two frame macroblocks |
| MBAFF pair, fields | the top field's 24 rows, then the bottom's |

The DMA mostly reads the slot through a second view at 0x6000-0x775F, sorted by columns, with the rows of the macroblock above first
(`picture.c:570-602`) [sum]:

| View | Pieces x bytes | What |
|---|---|---|
| 6000 | 4 x 40 | row above, frame (read in) |
| 6100, 6300 | 2 x 88 | row above, a field's 11 rows (read in) |
| 6400, 6700 | 4 x 96 | frame macroblock; the pair's second |
| 6580, 6880 | 2 x 192 | field macroblock; the pair's second |
| 6A00 | 4 x 136 | frame macroblock with 5 rows above it |
| 6C40, 70C0 | 2 x 280 | field macroblock with 11 rows above; the second field's |
| 7300 | 4 x 280 | frame pair with 11 rows above |

All sizes and gaps fit together. Where the slot keeps the rows above is not known, and we do not need it: that part of the view comes from our decoder's picture.
Concealment writes a colour into the slot and sends it through the same view (`dpb.c:614-678`), so **what a write sends must also go back into our decoder's picture**.

### Private to the units: ours to choose

These are not knowable from the firmware, because it only carries them from one unit to another or never sees them:

- **CABAC slice data between PU0 and PU1.** PU0's unit undoes the arithmetic code and PU1's reads its result. We pass the slice's bytes on, with a small
  header of ours (PU1 is never told `cabac_init_idc`).
- **Weights** (128 words): carried from PU0 to unit RAM 0 as they are (`slice.c:59-69`).
- **Motion records**: 16 or 20 words. Known: word 4 bit 31 is "field macroblock" (`units.h:232`); which words go to which corner shows in
  `direct.c:129-187`, but not the coding. We keep each picture's motion inside the device, by picture address, and give zeros but for that bit.
- **Implicit weights** at 0x5200: the firmware repairs them (`loop.c:253-271`); with the first word 0 it does nothing.
- **Coefficients, macroblock modes, intra borders, deblocking strengths**: never seen by the firmware.
- The CABAC row state that command 0xC writes: we never say "more to come", so it is never asked for.

## 5. The model

### Approaches

1. **One decoder behind the registers (recommended).** PU0's bitstream unit is real: bits, codes, SPS, PPS, slice headers, copying slice data. On PU1, unit
   0's first macroblock command decodes the whole slice into planes of ours, with prediction, transform and deblocking. Each later command reports one macroblock. Writing 601A fills the slot from the planes. Everything else counts and says "done".
2. **A pipeline, unit by unit.** Closest to the chip, but the formats between units are unknown and would all be made up; several times the work, slower, and nothing to check it against.
3. **No firmware; answer the ARM at the rings.** Fast, but output order, SEI, errors, both firmwares' protocols and timing would be ours to imitate, and it goes against how this project does everything else.

### Rules of approach 1

- **References are read from guest memory** as a slice starts, not kept from before: that has concealed macroblocks, and is right after a save or a jump in the stream.
- **Macroblocks are reported one at a time**, because concealment starts from the firmware's own count (`F1/pu1/decode.c:516-557`). A slice broken at macroblock k gives k good ones and then 7003.
- The lists that count are those in unit RAM; our unit 6 makes the final ones from them and the changes.
- Deblocking runs in macroblock order at the slice's end, with the slice's own settings, and keeps the undeblocked borders for intra prediction.
- A register, command or value outside section 3 stops the run.

### Risks

| Risk | Weight | How it shows |
|---|---|---|
| The reversed view and the DMA forms are read out of code, not seen | high | stage 2 of the bench: no start code is found, or garbage |
| Field and MBAFF: the most work, and no stream on the PC to test it | high | stage 7 |
| Speed: two more cores, that also spin | medium | measured in stages 2 and 4. PU1 runs its loop for every macroblock, 61,200 a second at 960x544 and 30 Hz [arithmetic]; its cost each is not measured |
| 2000 polls are over before a slice's data is in | low | the wait counts only polls between interrupts; else decode as far as the data goes |
| The IFTU's format 0x80140000: field modes and edge lines | medium | stage 6 |
| fw2's ARM side was only skimmed | medium | stage 8 |
| Two decoders in the tree | low | `avc_slice` writes Venezia's tables and cannot be used; share `stream_bits.h` and move the CAVLC tables to one place |

## Out of scope

Exact timing of the units; the cache; the ARM's trace and performance interfaces; clock gating effects; H.264 profiles above High, which the units do not have.

## 6. Assumptions to record in STANDINS.md

1. Byte lanes `a ^ (8 - size)`, for registers too.
2. The reversed view in PU0's bank 1, 0x400 above 0x1600-0x19FF.
3. `$rcfg` 16 KB and 64 KB; `$ccfg` and `$opt` 0.
4. Separate vectors without `$cfg` bit 3.
5. Interrupt register 3 selects edge or level.
6. DMA, scanner, divider and all units finish at once; order and number of interrupts are as the firmware needs.
7. One instruction a cycle, and countdown loops skipped in one step.
8. The slot's views at 0x6000-0x775F, and which rows each has.
9. A channel's address is set by a start, which then moves on.
10. Our own formats: CABAC data, weights, motion kept in the device.
11. PU0 never reports "more to come".
12. The first pixel of a column is at the lowest core address.
13. Ranges, page controls, register access, protection logs: kept, without effect.
14. 4030 reads 0.
