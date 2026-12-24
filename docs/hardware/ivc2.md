# IVC2, the vector unit of Venezia's cores

`src/cpu/mep/ivc2.{h,cpp}`: the unit and its operations. `src/cpu/mep/mep.cpp`: the bundles.

Sources: the processor description that Toshiba's port of the GNU tools has of it (read for what the
instructions are and do; none of its code is here), checked against the 14,054 bundles of Venezia's
firmware of 3.65 that following its calls finds, all of which decode; the parts of the sound decoders
that are reached through pointers it does not find. Where the two leave something open it says so below.

## Registers

32 of 64 bits. Element 0 is in the lowest bits, for bytes, halfwords and words alike. Control
registers of 32 bits:

| Number | What |
|---|---|
| 0, 15 | how many bytes a funnel moves, two of them |
| 1 | flags: a bit for each byte, from comparisons |
| 4, 5 | what was limited in a register's elements, by slot 0 and slot 1: set and kept |
| 6, 7 | the same for the accumulators |
| 8-11 | which bytes the four shuffles take |
| 16-23, 24-31 | two sets of eight accumulators of 32 bits; slot 0 uses the first, slot 1 the second |

## An operation

VitaEMU brings all of them into 28 bits, highest first: immediate (8), operation (5), `q` (5),
`p` (5), `o` (5). 0 does nothing.

| Operation | What |
|---|---|
| 01-03 | sums of bytes, halfwords, words |
| 04 | each byte from `q` or `p`, by the flags |
| 05-07, 09-0B | elements of `p` and `q` in turn, from the upper and the lower halves |
| 08, 0C, 0D | `q` moved up some bytes and filled from the top of `p` |
| 10 | one operand (`p` says which): copies, magnitudes, leading zeros, sums of pairs, one element everywhere, widening |
| 11 | control registers 0, 1, 15 and 8 to 11 to and from a register |
| 12, 13 | comparisons into the flags; alone, "and" what is there, "or" it |
| 14 | three operands (the immediate says which): sums, differences, averages, distances, logic, shuffles, narrowing, largest, smallest, shifts |
| 15 | shifts by an immediate, and clipping to a number of bits |
| 16, 17 | constants in every byte, halfword, word, or alone |
| 18, 19 | registers into accumulators and back, shifts of a set, exchange of the sets |
| 1C, 1D, 1F | bytes of a funnel, or sums, times a constant |
| 1E | products, added, subtracted, and as fractions |

A core instruction `1111 xxxx xxxx 0111` of 32 bits is one operation too, written another way;
`Ivc2::from_core_form` turns it round.

## Bundles

With bit 12 of `$psw` set a core runs bundles of 64 bits, on multiples of eight. The last 28 bits are
slot 1's. Before them:

- a core instruction of 16 bits and 20 bits for slot 0,
- a core instruction of 32 bits, and four zeros,
- or `1111`, 8 bits, `0111`, 20 bits: slot 0 with an immediate, and no core instruction.

All parts of a bundle see the registers as they were before it. `bsrv` and `jsrv` call into the other
mode: bit 0 of `$lp`, of a jump's register and of `$epc` says that the mode changes. A repeated block
ends one bundle after the one that `$rpe` names, as it does with instructions.

## Not in the description

- **The four shuffles** (operation 14, immediate 28-2B). The firmware loads control registers 8 to 11
  with constants whose digits are byte numbers, and then uses these: digit *i* chooses result byte *i*
  out of `p` (0-7) and `q` (8-15). Every use fits. `STANDINS.md`, 119. Operation 11 reaches these four
  as it does 0, 1 and 15: MP3's decoder does that.
- **Fractions** (1E with immediate 2 or 3). The description's program compares and limits these as if
  they had no sign, which cannot be meant. Here they are what the names say: the product doubled, the
  square of the most negative number limited, and sums limited. `STANDINS.md`, 120. Immediate 1 is the
  same for words without the doubling. For halfwords the description takes away the sign with it, which
  its name does not say; nothing asks for these, and they stop the run.

- **Counting flags** (operation 10, `p` 0C). The name says a sum by the flags. The video decoder clears a
  register, compares two sums with 2 and with 32, uses this after it and adds the halves; the standard
  wants 0, 1 or 2 there. So each byte whose flag is set goes up by one. `STANDINS.md`, 121.

Any other combination of bits stops the run. The core's DSP instruction (`1111 nnnn mmmm 0000`) is in
[venezia-video.md](venezia-video.md).

The branches of the core on the flags, `bcpeq` and `bcpne`, look at the first flag only. The
description compares all of them with the instruction's number, which is 0 in all 35 places; but there
the flags come from comparing words of which only the first is meant, and what is in the second is left
over from before.

The accesses that step their address afterwards (`lmcpa` and the like) have ten bits for the step. The
upper two are inverted when bit 7 is set, so that a program with the eight bits of older cores means
the same: `0F8` is -8, `380` is +128.

## Rings

Bits 10 and 11 of the second halfword of those accesses choose how the address goes on: 0 by the step, 2
round the ring from `$mb0` to `$me0`, 3 round that from `$mb1` to `$me1`. 1 has no meaning, and the loads
of bytes and halfwords without a sign have only 0.

- The two registers hold 16 bits: the lower halves of the addresses of the first and the last element.
- What is compared and replaced are the bits of the address up to the highest one set in either register.
- If those of the address, as it was for the access, are the last element's, they become the first's,
  whatever the step is. If not, the step is added: a step that jumps over the last element leaves the ring.
- A ring whose registers are both 0 stops the run.

So a ring that lies across a multiple of 64 KB goes wrong, here as in the description (`STANDINS.md`, 292).

One program uses this: the pitch shifter of the games' sound library, `0087FF10`, for its ring of 1,024
samples, which begins at any multiple of 8 (six loads, from `008803B8`; they stopped the run before). The test
`ivc2_pitch_shifter` runs that program: the same samples give the same sound wherever in the ring they
begin, and with a ratio of two a tone comes out an octave higher.

## What the firmware of 3.65 holds

Counted with this decoder, in the code itself; tables lie between and behind it.

| Image | Instructions | Without a meaning here |
|---|---|---|
| Venezia's, all of `00800000`-`008EADD0` | 190,819, and 58,780 bundles | 3 `dret` |
| The VIP's two, what calls and pointers reach | 65,830 | none |
| 13 of the Cmep's modules, its kernel and the second loader, the same way | 56,000 | none; no vector instruction either |

- `dret` is at `00800018`, `00800A2C` and `0080D3B8`: the way out of the debug exception. Nothing here
  raises that one, so nothing comes to them (`STANDINS.md`, 18).
- Products (1E) in Venezia's: 1,941 plain, 52 of immediate 1, all of them words, 355 of 2 and 311 of 3.
- The `dsp` instruction has 34 different codes there, all of them the bit reader's or the bin writer's.

Tested by the `ivc2_` tests, and by hand with pictures: a JPEG picture that the firmware makes is as
good as one that another encoder makes with the same tables (27.29 and 27.30 dB against the original,
9,001 and 9,024 bytes), and what it makes out of five kinds of JPEG picture (4:2:0, 4:2:2, 4:4:4,
progressive, grey) is within 4 levels of what another decoder does. Six seconds of a tune that another
encoder made into MP3 and AAC (192 kbit/s each), decoded by the firmware, are 39.8 and 41.4 dB from the
original, with no frame lost. 6,000 frames of a system tune in ATRAC9 decode without an error; there is
no original to compare these with.
