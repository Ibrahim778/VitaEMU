# Venezia's video hardware

Venezia's firmware decodes H.264 (Baseline and Main) and MPEG-4, and encodes H.264. It has help from
an instruction that reads bits, and from a unit that takes macroblocks apart. The kernel gives H.264
to the VIP, another processor, unless a program asks for this one.

Sources: what the firmware of 3.65 does with both. The codes and tables of the streams are the
standards' (ITU-T H.264).

## The bit reader

`src/cpu/mep/bit_reader.{h,cpp}`: the core's instruction `1111 nnnn mmmm 0000` with 16 more bits.

| Second half | What |
|---|---|
| `1000` | `Rn` = the next `Rm` bits, which stay |
| `2000` | `Rn` bits go; `Rn` = how many more are wanted |
| `3000` | the byte in `Rm` comes in; `Rn` = how many are wanted still |
| `8010 + r`, `9010 + r` | register *r* to `Rn`, and from it |

Registers: 0 control (1: the byte 3 after two zeros is dropped; 2: start codes are found too), 1 the
word of the next 32 bits, 2 and 3 bits beyond the word and their number, 4 how many bits came in, 5
what the last bytes were (1 nothing special, 3 zeros, 0 a start code; the program writes 4 at the
end), 6 kept.

Every core has one of its own. H.264's arithmetic code (CABAC) is decoded by the program with this
instruction alone.

A second set of codes (`0000`, `0001`, `4000`, `8000 + r`, `9000 + r`) belongs to the encoder: not
modelled.

## The macroblock unit

`src/hw/venezia/video_unit.{h,cpp}`, `avc_slice.{h,cpp}`: `0x004F5000`, registers of 32 bits, by number.
It reads a slice of H.264 that is coded with variable length codes (CAVLC) and writes what it finds
into eleven tables, a run of macroblocks at a time.

| Number | What |
|---|---|
| `00` | 1 resets |
| `03` | the version of the firmware's encoder; nothing reads it |
| `04` | what for: `F0000` H.264, `F0001` MPEG-4, `F0100` writing H.264 |
| `07` | command, below |
| `08` | its argument |
| `0A` | how a run ended: 0 all done and the slice goes on, 1 the slice ended before, 3 it ended with the last one, 129 the stream is broken |
| `0B` | how many macroblocks of the run were not done |
| `0D` | bits read; 0 is written |
| `14` | why the interrupt; 0 is written, and it goes away |
| `40` | macroblocks from the first of the run to the end of its row |
| `42 + 2i`, `43 + 2i` | table *i*, and its bytes for a row of macroblocks |
| `80` | 1: on |
| `83` | the picture: its width in macroblocks less 1 at bit 8, whole frames at bit 24, bit 0 the direct mode's 8x8 |
| `84` | bit 8: the 8x8 transform. The firmware refuses the High profile, so it is never set; it stops the run |
| `85` | the slice: its type at bit 24 (0 P, 1 B, 2 I), how many reference pictures each list has, less 1 and at most 2, at bits 8 and 0 |
| `86` | the slice's first column, at bit 16 |

Commands: 6 loads the stream that a chain of descriptors at `08` names (the next one, flags: 2 the last,
address, bytes); `n - 1` at bit 8 skips *n* bits; 16 runs as many macroblocks as `08` says. After
each of them interrupt 21 comes. The skip starts a byte early: *n* is 8 and the bit offset.

The tables, each filled without gaps from its start in every row:

| Table | For each macroblock |
|---|---|
| 0 | 16 bytes: skipped, type (intra types follow the 5 of a P or the 23 of a B slice), coded block pattern, 0, four types of the quarters, quantiser's change, 0, 0, 0, and 32 flags for the blocks that have coefficients: 16 of luma, 4 of Cb from bit 16, 4 of Cr from 20, and the DC of each from 24 |
| 1 | 16 bytes for 4x4 intra prediction: -1 as predicted, or the mode that was sent |
| 2 | a byte for an intra one: the prediction of Cb and Cr |
| 3 | 8 bytes where any reference index was sent, four for each list; the others are left as they were |
| 4 | the differences of the vectors, x and y of 16 bits, in the order of the stream |
| 5, 6, 7 | coefficients of luma, Cb, Cr: 16 of 16 bits for each block that has some, in their places in the block; chroma's DC takes four, as sent. An intra 16x16's DC and chroma's have room as soon as other blocks of the same component follow |
| 8, 9, 10 | the samples of a macroblock without compression |

### MPEG-4

`src/hw/venezia/m4v_unit.{h,cpp}`. The loads, skips and runs are the same; a run ends with the video
packet. Four registers of its own:

| Number | What |
|---|---|
| `C0` | bit 0 the short header (H.263), bit 8 no resynchronisation markers, the quantiser at bit 16 |
| `C1` | bit 0 a P picture, the DC threshold at bit 8, the vectors' range (fcode) at bit 16 |
| `C2` | the picture's width in macroblocks, the packet's first column at bit 8, its row at 16 |
| `C3` | 0 |

Tables 0 to 4 are a record of 8 bytes for each macroblock (type, quantiser's change, AC prediction, 0,
which blocks have something, which have more than a DC, which a DC, 0), vectors' differences, and the
coefficients of Y, Cb and Cr in raster order: 64 of a block, or 4 when there is only a DC. The DC is
the difference that was sent, though its prediction chooses the scan. The firmware reads streams with
data partitions itself.

### Writing H.264

The encoder's firmware decides on everything; hardware makes the bits. With variable length codes that is this
unit (`video_unit_encode.cpp`, `avc_writer.{h,cpp}`), from the same row tables, filled by the firmware. Its
commands are then: 6 where to write, `(n - 1) << 8` the first n bits, 16 so many macroblocks, 18 the slice's end, 5
how many bits it was. Status 16 says that the room was not enough.

With CABAC it is an engine of its own (`cabac_unit.{h,cpp}`), whose registers lie at `004E8000` in the RAM the
cores share. The cores make the bins, 32 in a word, with a second set of `dsp` instructions (`bin_writer.{h,cpp}`), and
put them into two buffers of 512 bytes at `014E8800`; the engine takes each buffer, finds every bin's context from
the syntax, and fills two buffers of output behind them. It also writes the slice's header, from eight registers at
`004E9000`.

## What comes out

The decoder's pictures lie macroblock by macroblock: 256 bytes of luma for each, row by row, and apart
from them 64 bytes of Cb and 64 of Cr for each.

## Checked

Tested by the `video_` and `bit_reader_` tests. By hand with four streams of 320x240, 30 pictures each,
that Windows' encoder made: Baseline, Main with B pictures, and both kinds of arithmetic coding, with
and without B pictures. The firmware decodes all 120 pictures, and every byte is the same as from
Windows' decoder.

MPEG-4, with streams a script made: I and P pictures, 4 vectors, half pixels, all escapes, changes of the
quantiser, packets, H.263 with and without groups of blocks, and an I picture with data partitions, 30
pictures each. They are within 61 to 68 dB of the script's own reconstruction, whose inverse transform
rounds otherwise. Not tried: the other quantiser with its matrices, fcodes above 2.

The encoder made streams of 30 pictures with both codings, 320x240 and larger, four slices, and rate control;
Windows' decoder reads them, 34 dB from the source at quantiser 28, and both codings give the same pictures. **It
stops the run** when a picture with CABAC is larger than its level allows (noise at quantiser 10): the
firmware goes on writing bins past the end of the buffers. Whether there is RAM on a console is not known.

Not tried in H.264: several slices in a picture, interlaced pictures (the firmware refuses them), streams with
errors.
