# DMA controllers

Source: the henkaku wiki page "DMAC", supplied by the user on 2026-12-21, condensed.
See `bigmac.md` for the Cmep's instance and `cmep-keyring.md` for its key slots.

The DMACs copy and fill memory in the background; DMAC5 and Bigmac also do AES, SHA,
HMAC, CMAC and random numbers. They are not MMU-aware: every address is physical.

## Instances

| Device | Address | Interrupts | Notes |
|---|---|---|---|
| DMAC0 | `0xE3000000` | 0x70, 0x71 | main and centre crossbar; faster for LPDDR2 |
| DMAC1 | `0xE3010000` | 0x72, 0x73 | same |
| DMAC2 | `0xE5000000` | 0x74, 0x75 | video crossbar, perhaps GPU; faster for CDRAM |
| DMAC3 | `0xE5010000` | 0x76, 0x77 | same |
| DMAC4 | `0xE0400000` | 0x78-0x7B | 16 channels; one interrupt per four channels |
| DMAC5 | `0xE0410000` | 0x7C, 0x7D | crypto; has a 32-slot keyring at `0xE04E0000` |
| DMAC6 | `0xE50C0000` | 0x7E, 0x7F | devkit SoC only |
| Bigmac | `0xE0050000` | none known | Cmep only; uses the SBL keyring |

DMAC0-3 and 6 have two channels and do only copy and set. Each channel has its own
interrupt. DMAC4 and DMAC6 support modulo addressing.

## Channel registers (0x80 bytes per channel)

| Offset | Register | Notes |
|---|---|---|
| 0x00 | src | |
| 0x04 | dst | or the destination key slot, with command bit `0x10000000` |
| 0x08 | len | bits 24-27 and 28-31: modulo length for src and dst (1: 1 byte, 2: 2, 3: 4, 4: 8, 5: 16, 6: 64; other values act as 64) |
| 0x0C | cmd | |
| 0x10 | src key slot | |
| 0x14 | iv | address of the IV, or of the SHA context (state and length); updated by some operations |
| 0x18 | block size | bits 0-15 src, 16-31 dst; must be at least the modulo length |
| 0x1C | ctrl | write 1 to start, 0 to cancel |
| 0x20 | chain start | write the address of the first tag to run a chain; 0 starts nothing (the crash dump writes it before `ctrl`) |
| 0x24 | stat | see below |
| 0x28 | interrupt status | bit 0 complete, bit 1 error; write the value back to clear |
| 0x2C | coherency mask | bits 0-8 src, 9-17 dst, 18-26 set by the driver. Seen: `0x3E7F3` memcpy, `0x3E600` memset, `0x3FFFF` crypto |
| 0x30 | IV coherency mask | bits 0-8 read, 16-24 write. Seen: `0x01FF01FF` |
| 0x34 | set value | 32-bit fill value for the set command |
| 0x3C | random value | DMAC5 and Bigmac: each read gives a new random word, with no setup |
| 0x40 | error src | |
| 0x44 | error dst | |
| 0x48 | error len | |
| 0x4C | current tag | address of the tag being run |

Status bits: `0x1` busy, `0x2` aborted, `0x8000` unknown start error, `0x10000` read
error, `0x20000` write error, `0x40000` illegal configuration, `0x80000` tag error,
`0x100000` zero-byte error.

## Device registers after the channels

Two-channel devices: channels at 0x000 and 0x080; 0x100 and 0x104 unknown (set through
SMC 0x168 and 0x169); 0x110 bus error address, 0x114 bus error attribute, 0x118 and
0x11C the secure pair.

DMAC4: sixteen channels from 0x000 to 0x7FF; the same block at 0x800-0x81C; interrupt
gates at 0x900 + 8n (active mask, enable mask) for channel groups 0-3, 4-7, 8-11,
12-15; four more unknown gates at 0x920.

DMAC5: as the two-channel layout, plus external keys of 0x40 bytes (up to 256 bits
used) at 0x200 for channel 0 and 0x280 for channel 1.

Bigmac: channels at 0x000 and 0x080; 0x104 busy channels (read-write), 0x108 disabled
channels (read-only), 0x118 bus error address, 0x11C bus error attribute; external
keys of 0x20 bytes, write-only, at 0x200 and 0x280.

## DMAC5 keyring, `0xE04E0000`

32 slots of 0x20 bytes from offset 0 (the source says 0x40; the 3.65 `secure_kernel`
writes slot 0x1B at `+0x360`, and 32 of them end where the settings begin). Offset 0x400: bit n lets the non-secure world
access slot n (secure-only register; `0x200000FF` at boot, so slots 0-7 and 0x1D).
Offset 0x404: unknown, `0xFFFFFFFF` at boot, perhaps enabling DMAC5's use of each slot.

Slots 0-7 and 0x1D are writable from ARM. 0x1B: kernel coredump key, set by
secure_kernel command 0x1001 from Cmep slot 0x51A. 0x1C: set by rmauth_sm. 0x1E-0x1F:
set by mgkm_sm.

## Commands

Low bits: `0x00` copy, `0x0C` set, `0x04` random, `0x03` SHA-1, `0x0B` SHA-224, `0x13`
SHA-256, `0x23`/`0x2B`/`0x33` the HMAC forms, `0x01`/`0x02` AES-ECB encrypt/decrypt,
`0x09`/`0x0A` AES-CBC, `0x11`/`0x12` AES-CTR, `0x41`/`0x42`/`0x49`/`0x4A` DES (not on
Bigmac).

Flags: `0x80` external key; `0x000`/`0x100`/`0x200`/`0x300` key size 64/128/192/256;
hash stage `0x000` one-shot digest, `0x400` init, `0xC00` update, `0x800` result;
`0x1000` raise an interrupt on completion; `0x01000000` and `0x02000000` cache-coherent
src and dst; `0x04000000` and `0x08000000` cache-coherent IV read and write;
`0x10000000` destination is a key slot.

This page's hash-stage values (init `0x400`, update `0xC00`, result `0x800`) are the
ones to implement; the Bigmac page names them more loosely.

## Operation

One-shot: check `stat` is not busy (writing 0 to `ctrl` cancels), write the transfer
registers, write 1 to `ctrl`, then wait for busy to clear or for the interrupt.

Chained: build tags in memory and write the first tag's address to `chain start`. A
tag is eight words: src, dst (or key slot), len, cmd, src key slot, iv, block size,
next tag. The next-tag value `0xFFFFFFFF` ends the chain.

An interrupt is raised when a command with `0x1000` completes, or on an error. On an
error the aborted bit and a cause bit are set in `stat`, and `current tag` names the
tag.

## What the emulator has

Bigmac, and `Dmac` for controllers 0 to 6: copy and fill, one at a time or in a chain, with
their interrupts (`docs/STANDINS.md`, 108). Controller 5 has random numbers as well, AES in
blocks by themselves and chained blocks, SHA-1, SHA-256 and the HMACs of both. All are done as
they are started. The other ciphers and hashes, addresses that wrap and anything else stop the
run, with the command in the message; so does an address that is not memory.

A key is the controller's own (`0x80`), or a slot's; one that was never filled stops the run.
The length of a hash has bit 28 set, for a result that goes to one place. Chained blocks leave
the last block of cipher text at the IV. A hash in pieces keeps eight words and a length of 64
bits there, 40 bytes; how the hardware writes them is not known (`docs/STANDINS.md`, 114).

A command of controller 4 with a device's number in bits 14-23 is a sound transfer, which takes
its time ([audio.md](audio.md)).

Controller 5's keyring is on both buses: the Cmep's side has the 32 slots, and the ARM's
`+0x400`, `+0x404` and the slots that `+0x400` opens. Nothing of it can be read. What is written to a key slot, and controller 5's own key registers, are never shown in a
trace.

Tested by `dmac_copies_and_fills`, `dmac_ciphers_and_hashes`, `vita_machine_dmac_keyring_masked` and `dmac_paces_sound`.
