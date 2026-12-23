# Milestone 5, stage 4: the syscon's link. Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: superpowers:executing-plans, inline in the main session (the
> user's decision). No implementer or reviewer agents, no advisor calls.

**Goal:** the real syscon firmware answers a SoC played by a test: plain commands, both handshakes, the NVS, the
scratchpad, a sealed read, and a sealed write that can be read back from the journal.

**Spec:** `../specs/2026-12-22-milestone-5-syscon-design.md`, "The link", "Frames and speed", stage 4.

## Global Constraints

Those of [stage 3's plan](2026-12-23-milestone-5-stage-3-ernie-board.md). Merges and pushes are approved (2026-12-23).

## What the chip does [psp2 `csi.c`, `dma.c`, `host.c`; trial]

- Serial channel 0 of unit 0: `SMR00` `0x0020`, `SCR00` `0xF087`, `SDR00` `0x0200`, so a bit takes 4 clocks and a byte 4 us. The
  low byte of `SDR00` is the data, the high byte the divider. `SSR00` bit 6: busy; bit 5: a byte has come. The end of a byte is vector `0x1E`.
- DMA channel 0 stores what comes, channel 1 sends. Mode `0x06` and `0x46`, trigger 6: the end of a byte. Bit 7 of the
  mode moves one byte at once. The ends are vectors `0x1A` and `0x1C`. Channel 0 goes first.
- A frame: the SoC raises P1.6 (INTP5, rising). P5.7 falls, bytes pass, P5.7 rises.

## Review Focus

1. A byte sent while one is on its way, or by a channel that is off or set up otherwise: stops the run, no value shown.
2. A DMA address outside RAM, or a mode nobody uses: stops the run.
3. The channel stopped in the middle of a byte: the byte never ends.
4. A request raised twice without falling: one frame.
5. A sealed request out of order: refused with `0x14`, and the NVS is unchanged.

## Tasks

- [x] **1. `K0rHostLink`** (`src/hw/syscon/k0r_host_link.{h,cpp}`): registers above, `on_byte`. `K0rRegister` gets
  `read_low` and `write_low`. Tests `k0r_link_byte`, `k0r_link_dma`, `k0r_link_refusals`.
- [x] **2. The board's lines:** `ErnieBoard::request`, `on_byte`, `on_frame_done`. Test `ernie_link_lines`.
- [x] **3. The real firmware:** `ernie_real_commands`, `ernie_real_sealed` (run twice, the same end).
- [x] **4. Documents:** `ernie.md` "The link", STANDINS 85 and 88, this plan's results. Whole suite, with and without firmware, and Release.

## What came out

- The longest frame took 1.0 ms. Every command of the plan gives the expected answer, and the sealed write is in the journal.
- This firmware's version is 1.0.6.13.
- **The SoC loses its power when P5.6 falls, not P9.5** (the design, "Power-on" 5): P9.5 stayed high for the 6 s watched.
- The last step of the `0xF` handshake is a phrase both sides know. To a wrong one the syscon answers status 3 with the right one
  sealed inside, so the test learns it at run time and nothing of it is written down.
