# The GPU

A PowerVR SGX543MP4+: four shader cores and what cuts a picture into tiles, at `0xE8400000`
(size `0x20000`), interrupt 52. A program of Sony's, the **microkernel**, runs on the cores and
takes commands from the driver. **VitaEMU does not run it.** `Sgx` and `GpuQueues` take the
commands as it would (`STANDINS.md`, 103), and `Renderer` does the drawing on the host
(`STANDINS.md`, 106).

Sources: runs of the 3.65 firmware, and how its driver and graphics library build their
commands. What is not listed here is not known, and stops the run.

## Registers

Banks of `0x4000` bytes: every core at once, what they share, then each core's own.

| Offset | |
|---|---|
| `0x12C`, `0x130`, `0x134` | events, interrupts on, clear. `0x4000`: the microkernel has done something |
| `0x110`, `0x114`, `0x118` | the same for a second set: on, clear, events |
| `0x144` | a timer |
| `0xA0C + 4n` | sixteen places where programs are; bits 25:0 are the address over 64 |
| `0xA68` | the program of the events |
| `0xC78`, `0xC84`, `0xC38 + 4n` | which page directory the microkernel uses, and the directories |
| `0x8AC0`, `0x8AC8` | writing 1 starts the microkernel; tells it of a command |

The rest keep what the driver writes.

## Memory

A directory of 1,024 entries, 4 MiB each: bit 0 valid, bits 3:1 the size of its pages (4 KiB to
4 MiB in steps of four), and where the table of pages is. An entry of that table: bit 0 valid,
and the page.

## Commands

The word at `+0x10` of the event program is the address of the control block. In it: at `+4`
where the microkernel leaves its state for the driver, at `+8` a ring of 256 commands (written,
read), at `+0xB4` the commands, 32 bytes each. The first word is where the microkernel's code
for it is:

| Command | |
|---|---|
| `0x08A` | power: off, idle, on |
| `0x0A1` | hold a context, or let it go on |
| `0x0F6` | one more piece of geometry in a render context's ring |
| `0x0C1` | one more copy in a transfer context's ring |
| `0x113` | forget a context or a render target |
| `0x130` | look at the rings again |
| `0x151` | what the microkernel was built for |

A command in a ring waits until the counters it names have the values it names. When it is done
they are counted up, its status words are written, and the driver gets an interrupt. The last
piece of geometry of a scene is followed by the picture.

The copies, fills and halvings of `0x0C1` are done by `transfer.cpp`: see Transfers.

## Transfers

The words that libgxm's three calls make, for the 2D engine (PTLA); they were seen from no run
yet. At most 26. A colour key comes first: `2`, the value, the mask. Then:

| | |
|---|---|
| copy, halving | source, address, position (top byte `0x10`), size; destination, address; control, position, size |
| fill | source, address; destination, address (the same surface); control, colour, position, size |

A surface word: top byte `0x40` for the source, `0x50` for the destination; bits 23:22 the
layout (0 linear, 1 tiled, 2 swizzled), bits 20:16 the format, bits 15:0 the stride in bytes,
signed. A position and a size are x, or the width, in bits 25:13 and y, or the height, in bits
12:0. The control word is `0x60000000`, plus `0x10` fill, `0x20` a colour key, `0x100` with it
to pass what matches (else it is rejected), `0x80` halve.

Row y of a linear surface is at address + y * stride. Colours go through 8 bits: fewer are
widened by repeating them, more are cut to the top ones. A key is matched against the source
widened so, and ANDed with the mask before it is compared; with Y, Cb and Cr against the pair of
pixels as the destination has it; with 10 bits on both sides against the pixel as it is. Y, Cb
and Cr change only their order. The colour of a fill is red, green, blue and alpha from the
lowest byte, or Cr, Cb, Y and alpha, or, for 10 bits, the pixel itself.

The sizes, places, layouts and formats that the library refuses stop the run, and so do swizzled
Y, Cb and Cr. Tested by the `gpu_transfer_*` tests in `tests/tests_gpu_transfer.cpp`.

## What is checked, and what has no effect

Of the words that the driver gives with a command, those that are always the same are looked at,
and anything else stops: the flags (`0x17C00477` may be set) and the control word (`0xEFBC`) of a
geometry command; how many sources, statuses, patches and transfer words it has (8, 32 and 4,
12, 26); what the tiler is set up with (primitives `0x04000000`, control bits `0x02C80000` at
most, `0xA2` for the near clip, the two sample words, nothing redirected); and of the details of a
picture the pixel back end, the drawn-in-parts bit, the bias of the scene (`0xE9`), the two
measures of a triangle that stands on edge, and the tiler's samples, which must be the
picture's.

Of the state: words 9 and 13 are 0; a region has tiles and a mode only; the cull word has the
side and the least *w* only; a vertex has no other values than those named below; the depth bias
is 0 (only the visibility index shares its word); bit 10 of the depth word is 0. A picture starts
at its corner.

Read, and without any effect on a picture here: the frame and scene numbers; the size of the
background object; how many vertex partitions and how large the split of primitives; the layout
of the tiler's tile memory; the large-target bit; how the hidden surfaces are split between the
cores (`ISPRender`); the size of the tile's program and its data; the filter words of the pixel
back end (used only to make a picture smaller, which stops); bit 9 of the depth word, which the
library always sets, and its bits for lines and for the visibility test while both are off (both
stop); the back face's three words while drawing is one-sided; the width in bits 31:28 of the
depth word for triangles.

## Geometry

A stream of words, by the top four bits of each:

| | |
|---|---|
| `0`-`3` | goes on at that address over 4 |
| `4`, `6` | runs a small program (PDS) that loads state, or constants for the vertices |
| `8`-`B` | draws: 22 bits of count, bits 29:26 the shape (0 triangles, 1 lines, 3 a strip, 4 a fan), the indices, and the PDS program that loads a vertex |
| `C` | ends |

The fourth word of a draw, if it is not 0, is how many indices there are: they are gone through
again and again until the count is reached, and each time makes a copy of the shape. The PDS
program that loads a vertex goes by the vertex's number, or, with bit 17 of `67800070`, by the
copy's. That instruction multiplies 16 bits of the number by the stride. For numbers of 32 bits
three more follow: `67810030` (the upper half), `F7301030` (moved up by 16) and `47606070` (added).

A block of state is a word that says which words follow: depth and stencil (0-5), the programs of
the pixels (6), the rectangle of tiles (7), the viewport (8), what a vertex has (10, 14), the
least *w* (11), culling (12), and which texture coordinates are kept as 16-bit floats between the
vertices and the pixels (15, a bit each: read from what the firmware's programs do, not proven).

Of the depth word: bits 24:22 the test (1 nearer, 2 the same, 4 farther, and their sums), bit 20
the depth stays as it is, bit 21 no colour, bit 8 a stencil test, bits 27:25 the kind of pass,
bits 17:15 the polygon mode, bit 19 the last pixel of a line is filled, bits 31:28 the width of
points and lines less one.

## Programs

**PDS** programs copy: memory to registers for a vertex or for constants, interpolated values
and textures for a pixel, and then they start a USSE program. Their data come first, in two
banks of two words in turns.

What a pixel is given is one word each: bits 15:12 the value (0-9 texture coordinates, 10 and 11
the colours, 13 the pixel's place on the screen, 15 none), bits 23:22 how many channels less one,
bits 29:28 and 20 the format (coordinates: 0 32-bit floats; colours: 0 bytes, bit 20 32-bit
floats; both: bit 29 16-bit floats), bits 3:0 the coordinates at which a texture is read (15
none). Bits 25 and 11 say that no more values, or textures, follow. The PDS instruction says how
many registers the value and the texture take, and the next one the format of what a texture
gives.

A picture is written as four bytes a pixel, or, with bit 24 of the first word that the end of a
tile gives, as four 16-bit floats, eight bytes a pixel: then a pixel program has two output
registers. Bits 21:20 are the order of the channels, as for textures (format 0x1B; 0x0B is one
16-bit float).

**USSE** instructions are 64 bits, by the top five:

| | |
|---|---|
| `00`, `03` | multiply and add; `03` also dot products, with the internal registers |
| `01`, `02` | multiply, add, least, greatest, slopes, dot product: 32-bit and 16-bit floats |
| `04`, `05` | two operations at once, on three and on four channels: one writes any register, the other an internal one |
| `06` | reciprocal, reciprocal root, logarithm and power of 2, of one value |
| `07` | move; or choose one of two by a test of a third, for each channel |
| `09` | test a value, a sum or a difference, and keep the answer in one of four predicates |
| `08` | convert between formats |
| `0A`-`0D` | and, or, xor, shifts |
| `10`, `12` | blend four bytes with four |
| `14` | multiply and add whole numbers of 16 bits |
| `1C` | read a texture: smaller or larger by the pixel's neighbours, by a level, or by slopes that the program gives |
| `1D` | read up to 16 words of memory |
| `1F` | phases, waits, branches, steps of repeats, the end |

A register is 32 bits: a float, two halves or four bytes. Bit 18 of the high word ends a program
in groups `03`, `06`, `07`, `08`, `0A`-`0D`, `10` and `12`. Blending is done by the pixel program
itself, which finds the colour that is there in its first output register.

Most instructions can be made to count only where a predicate is true, or is not. A branch says how
many instructions on, or back, from itself. Vertices and pixels run 64 at once: when they part
at a branch, those furthest behind go on first until they meet again. A move that repeats goes on
two registers each time, or by the steps that an instruction before it gives; a dot product that
repeats takes the next four registers and writes the next channel. An address for a load is one
word short of the first word, unless the instruction says that it is not.

Of the 4,840 instructions in the 199 shader programs of the 3.65 firmware's modules all but one,
a conversion that repeats, are known.

## Textures

Four words: filters and what is outside, layout, format and size, address, palette and the order
of the channels. Layouts: swizzled (x and y bits in turns, y first), linear, tiles of 32 x 32,
linear with a length of its own, and cube maps. A swizzled texture of any size is placed as in the
powers of 2 that hold it. Formats: all of the library's but ETC1, which it refuses at its level.

The top bit of the fourth word says that whole numbers are read as 0 to 1 (signed: -1 to 1, the
least one too); without it they are read as they are. 2-10-10-10 is always 0 to 1. Bits 28:27 of
the first word turn channels from sRGB (8-bit kinds only): 1 red, or red, green and blue; 3 red
and green of two channels. Alpha stays. 32-bit integers and floats come as their bits and cannot
be mixed; X8U24 with its first order gives the 24 bits of depth as an integer, else 0 to 1.

PVRT and PVRT II (`texture_blocks.cpp`) give what the SDK's `psp2pvrt -d` gives: each colour is
widened to 8 bits from the bits it has, mixed in full and cut off; at 2 bits a pixel the picks
between are the mean of the picks around, not of their weights. PVRT II's second bit, taken from
the upper left of the four blocks around a pixel, turns the mixing off; the pixel then has its own
block's colours, or (with the first bit) one of a palette of the four blocks'.

Y, Cb and Cr are turned into red, green and blue with one of the two conversions of the scene: in
three planes (bit 0 of the order puts Cr first, bit 1 chooses), in two planes (bit 0 clear: Cr in
the first byte of each pair) or two pixels in four bytes (orders 0 to 3, bit 2 chooses). A
conversion is six words of the render details, two numbers to a word: what Y, Cb and Cr each add
to red, green and blue (12 bits, 512 is 1), then what is added to each (13 bits, 2 is one step of
255). The words are at 52 and 56, their last two at 60 and 62, and 61 and 63. Planes are spaced as
for powers of 2 unless the texture was made with a count of no copies (15).

A texture can have smaller copies of itself: bits 20:17 of the first word are how many more (15:
made with none at all). Swizzled, they follow the picture without a gap, each half as wide and
high as the one before (the pictures in the firmware's own files prove the order); linear and
tiled ones are spaced as for the powers of 2 that hold the picture. Bit 9 mixes the two nearest
ones; without it the nearest one is read. Bits 26:21 are added to the level, in eighths, 31 being
nothing. The level is the logarithm of the longer of the ways, in pixels of the texture, to the
next pixel and to the next line. A least level is in bits 27:26 of the fourth word and, its high
half, bits 1:0 of the address.

A cube map has its faces one behind the other: +x, -x, +y, -y, +z, -z, laid out as in Direct3D.
With a count of copies each face has room for all of them down to 1 x 1, rounded up to 2 KiB for
large ones. A border (modes 4 to 7) lies before the pixels: the corners of 13 sizes, then the four
edges (below, left, right, above) of every size from 1 up. Mode 5 goes all the way into it, mode 7
half, 4 and 6 leave it out.

## Reading a texture from a program

A fetch for every pixel (PDS): bits 9:8 of the iterator's word say how the coordinates are
taken, 1 as they are, 2 the first two divided by the fourth, 3 as a direction into a cube map.
The instruction that fetches has in bits 5:4 what is given (0 the texel as stored, 2 16-bit
floats, 3 32-bit ones) and in bit 6 that the program asked for fewer than four channels: then as
many as the registers hold and the texture has. The registers it takes can be more than it fills.
Iterator `F800` with a texture has no coordinates: it is the pixel of the same place, for what the
target held before, and gives as many values as that has, two 32-bit floats for example.

Instruction `1C`: bits 43:42 the coordinates (one, two, or a direction), 41:40 the level (by the
neighbouring pixels, the same with a bias added, given, or by slopes: of a cube map three values
across at the operand and three down four registers on), 47:46 what is given, as above, and bit
51 that fewer than four channels were asked for: as many as the texture has. Projection is the
program's own division.

As stored is a texel's channels in the order the swizzle gives them, each at its width, the first
in the lowest bits: bytes, 16-bit whole numbers and floats, 32-bit values with every bit. What
is taken apart into bytes (4 to 6 bit channels, blocks, palettes) is given as those bytes.

A cube map's level is from how the place in the pixel's own face changes (the quotient rule on
the direction and its differences).

## Fixed point, local memory, byte tests

10-bit fixed point (lowp) is signed, 1.0 is 255, and reaches from -512 to 511. Three channels
are in a register from bits 0, 10 and 20, the fourth in bits 0 to 9 of the next. Only packs to
and from floats are known.

`1D` and `1E` with bit 10 of the upper word work on the memory that is each instance's own: a
base, and a register with the offset in its low half and the size of one instance's part in the
high half. It is kept in the machine for one run; reading what was not written stops.

A test of bytes (unit 2, operation 8) compares one byte with another, without a sign.

## Colour surfaces

The first word that the end of a tile gives: enabled (bit 16), the format (bits 31:28 and
24:23), the swizzle (21:20) and the layout (27:26: linear, tiled, swizzled). Then the address,
the stride in pairs of pixels less one, the least x and y with the logarithms of the size in
tiles of 16 above them, and the greatest x and y. Nothing outside the least and greatest is
written.

A pixel is the first bytes of its output registers: of 8, 16 or 32 bits a channel, one to four
channels, in the order of the swizzle. Formats that are converted (packed ones, `F11F11F10`, a
register of another format than the surface's), gamma, dither and the downscale stop. A tiled
surface is tiles of 32 x 32 along its stride; a swizzled one takes the bits of x and y in turns
and must be written whole. The mean of samples is known for bytes and for four 16-bit floats.

Samples: two lie one above the other, four in two columns and two rows. A state that leaves out
the viewport gives positions on the screen; only a w of 1 is known.

## Drawing

Corners are transformed as the geometry comes. When the scene is complete, up to 24 host
threads draw tiles of 32 x 32 pixels, each from the background program to the last triangle, and
write them to memory. The tiles do not share anything, so the picture does not depend on the
threads. A program runs for up to 64 pixels at once, see "How a program runs". A tile that was
drawn before from the same things is not drawn again, see "What is not done again".

Drawn so: colour as below, one, two or four samples a pixel.

### Lines

A line list (shape 1) needs the polygon mode *Line* (1) in the depth word: libgxm's debug checks
ask for exactly that. The other modes (triangles drawn as lines or points) stop. Two indices are
a line, one that is left over is dropped. A line is cut at the near plane like a triangle and
then drawn as two triangles (`STANDINS.md`, 230-232): as many pixels as it is wide (1 to 16)
across the longer of its two ways (x if both are alike), the values of each end all across it.
Along that way it takes the pixels whose middle lies from the first end up to the second, the
first one in and the second out. Lines are not culled. A line with two-sided drawing, a depth
bias or the last pixel filled stops.

Word 142 of a command is `0xC0000000` for four samples a pixel. Word 165 has the places of the
samples in sixteenths of a pixel, four bits across and four down for each: `0x88` for one in the
middle, `0xEAA26E26` for four. `0x40000000` in word 142 is two samples. Bit 22 of the instruction that ends the program for the end of a
tile gives memory the mean of the samples. Each sample has its own depth, stencil and colour. A
pixel is shaded once, at its middle, as long as the colours that are there already are the same
in all its samples, and else once for each.

Tested by the `gpu_*` tests in `tests/tests_gpu.cpp`, `tests/tests_gpu_draw.cpp` and
`tests/tests_gpu_textures.cpp`, and by `tests/tests_usse.cpp`.

## Pass types, depth in memory and the other states of a primitive

- Discard and depth replace: the pixel program runs first, then depth and stencil are tested
  for the pixels that it did not kill, with its depth where it gave one.
- Mask update: the covered samples take bit 25 of the stencil word as their mask, without any
  test. A sample without a mask is not drawn.
- Depth, stencil and mask are loaded before a tile and stored after it, as the control word
  says (`src/hw/gpu/surface.cpp`): bit 1 load, bit 2 store, bits 3-10 the stride in 32 sample
  tiles less one, bit 12 and 16 tiled, bits 13-15 and 17-19 the planes (stencil, depth, mask),
  bit 20 enabled, bits 21-23 and 24-26 the depth's type (float, packed with stencil, 16 bit).
- Two-sided drawing takes the back words for faces that run with the clock. The depth bias is
  its units in the least step of the stored depth plus its slope factor in the steeper slope.
- Visibility counts the samples that pass, into the first core's table.

## Which thread does what

A scene is complete, for the console, in the instruction that asks for it. On the host it is
drawn while the console goes on (`src/hw/gpu/renderer.cpp`), and nobody can tell:

- The thread that runs the console reads the commands, runs the vertex programs (large draws
  in groups of 64 on up to 8 threads) and looks up what the pixels need.
- One other thread sets up the triangles and shares the tiles out among up to 24 workers. It
  takes the pictures in the order in which they were asked for.
- The pages that a picture is drawn to are closed until it is drawn (`src/core/ram_gate.h`):
  whoever touches one, emulated processor or device, waits.
- A texture with closed pages, because it is still being drawn, is left to the drawing thread,
  which finds it finished when its turn comes. Of its open pages that thread gets a copy.
- What fails there is thrown when the frame after the next begins, always the same one.

## How a program runs

A program runs for up to 64 vertices or pixels (lanes) at once.

- The pixels of a triangle in a tile are taken together, from all its lines, for they do not lie
  over each other. They come in eights of a line, only those of which something is covered.
  Where a program needs the neighbours of a pixel, for slopes and for the levels of textures,
  they come in pieces of 8 x 2 instead: 16 lanes, the upper line, then the lower one.
  A vertex has no neighbours: its slopes and levels are 0.
- With AVX2 (on ARM processors NEON, by way of SIMDe) the common instructions go eight lanes at a time (`usse_eights.cpp`), two 16-bit
  floats of one register at once. Where the operands are is looked up when the program is read.
  Textures are read in the same way (`texture_eights.cpp`), and so are the values between the
  corners, the depth test and the samples' mean (`lanes.cpp`).
- What follows from constants alone is worked out once for each draw (`UsseMachine::settle`). A
  program that gives one colour does not run at all.
- `log2` and `exp2` are our own, sums and products in one order: the C library's differ in the
  last place from processor to processor. A result that is not a number is always `0x7FC00000`.

### What is not done again

Most programs draw the same picture sixty times a second, or nearly the same.

- `KeptTiles` (`kept_tiles.h`) has for each place on the screen up to eight tiles that were drawn
  there, each with all that its colours follow from: what the picture's tiles share (samples,
  the start of depth, stencil and mask), the tile's colours after the background, and for each
  triangle its places, planes and values and the numbers of its program and textures. All of it
  is compared, not only a hash. A tile is kept when it comes for the second time. Past 128 MiB in all,
  everything is forgotten before the next picture (`gpu_kept_tiles_limit`). Left out are
  tiles that leave more than colours (depth or stencil in memory, counts of what is visible) and
  programs that read memory.
- A texture gets a new number whenever its memory has changed (it is compared for every picture,
  as before), a program when its words or its uniforms have. `ProgramCache` (`programs.h`) finds a
  program by its words, for drivers copy the same one to another place for each picture.
- The usual background is what the target held before. It is read from the surface itself, tile
  by tile, and not made into a texture first. If its program only hands it on, it does not run.

`gpu_picture_again` changes one thing at a time about a picture that is kept and compares with a
renderer that has never drawn before.

The plain way gives the same bits, and stays for everything else and for processors without
AVX2. `gpu_usse_eights_agree` compares both for some 18,000 made-up instructions of all formats,
`gpu_usse_settled` programs before and after `settle`, `gpu_picture_same_every_way` whole
pictures with 1 and 16 threads, with and without AVX2.

What it takes, as processor cycles for a scene (millions, scenes recorded with 2f66450 and replayed
on one thread, the least of three runs in turns on a busy computer, December 2026; the middle of
the three is up to 10 % more). "First" is the plain way that there was before AVX2, from other
recordings:

| | first | before | now | of it the console's thread, before | now |
|---|---|---|---|---|---|
| Home screen | 156 | 34.6 | 26.4 | 3.7 | 1.8 |
| A Live Area | 55 | 25.7 | 19.5 | 3.6 | 1.6 |
| Settings | 63 | 29.3 | 5.8 | 5.5 | 1.1 |
| Browser | 59 | 30.1 | 5.9 | 5.3 | 1.2 |
| Camera | - | 21.1 | 6.0 | 5.5 | 1.0 |

With many threads all of them together need more, some 10 million for a scene with 24: each has
to fill its own caches.

On the home screen nearly all of the cost is in two pictures of the eight of a frame, one with
some 11,000 small triangles and one with 4,000 and four samples a pixel, which move. Reading
textures between their pixels and sums of 16-bit floats are the largest parts there, the rest is
spread thin. In the others it is mostly waiting for memory: the old and the new pixels of each tile.
Pixels that are drawn over later are up to half of all, but nearly all of those are the cheap
copy of a background: to find and skip them does not pay.
