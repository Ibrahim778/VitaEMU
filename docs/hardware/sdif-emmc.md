# SD host controller (SDIF 0) and the eMMC card

Sources: psp2 `security/second_loader/sdif_emmc.c`, read as specification; the SD Host
Controller and JEDEC eMMC specifications for the register and command meanings.

## Host controller, `0xE0B00000`

The Cmep and the ARM see the same controller at the same address. Its ADMA2 transfers go
through the Cmep's bus whoever starts them, so a descriptor that points at memory only
the ARM has (`0x80000000`, `0x1C000000`) stops the run before a byte is written.

The ARM has two more controllers of the kind, `0xE0C00000` (`sdif1`) and `0xE0C10000`
(`sdif2`), with nothing in them (`docs/STANDINS.md`, 79). The present state of an empty
one reads `0x00020000`, and every command ends in a command time-out.

Only what second_loader and the non-secure kernel boot loader drive is modelled. Any other offset, or a listed offset at
another width, stops the run.

| Offset | Width | Behaviour |
|---|---|---|
| `0x04`, `0x06` | 16 | block size (low 12 bits used), block count |
| `0x08` | 32 | argument |
| `0x0C` | 16 | transfer mode: bit 0 DMA, bit 1 block count used, bit 4 read |
| `0x0E` | 16 | command: index in bits 13:8, response type in 1:0, bit 5 data follows. Writing it runs the command at once |
| `0x10`-`0x1C` | 32 | response. A long response sits eight bits down, without its checksum byte |
| `0x20` | 8/16/32 | PIO data; reading with nothing waiting is a fault. Never shown in traces (`<masked>`): it carries sector contents |
| `0x24` | 32 | present state: bit 17 stable, bits 16 and 18 card present, bit 11 PIO data waiting; the inhibit bits read 0 |
| `0x28`, `0x29`, `0x2E` | 8 | host control, power, timeout: stored |
| `0x2C` | 16 | clock: stored; bit 1 (stable) follows bit 0 |
| `0x2F` | 8 | reset: bit 0 clears every register, bits 1 and 2 drop pending data; reads 0 |
| `0x30`, `0x32` | 16 | normal and error status; writing a one clears a bit. `0x30` bit 15 reads as "any error" |
| `0x34`-`0x3A` | 16 | status and signal enables: stored, and nothing more: status is shown whatever they say, and no interrupt is ever raised, although every loader enables it (`docs/STANDINS.md`, 39) |
| `0x58` | 32 | ADMA2 table address |

Status raised by a command: bit 0 always; bit 1 as well for a response with busy and
for a finished DMA read; bit 5 when a PIO block waits, then bit 1 once the last byte
is read. A command nobody answers sets error bit 0.

ADMA2: 8-byte descriptors (attribute, 16-bit length with 0 meaning 0x10000, 32-bit
address). Attribute must be valid with "transfer"; bit 1 ends the table. The whole
table is checked (every target must be RAM, the table must cover the data) before a
byte is written. SDMA, links and data towards the card are not modelled and stop.

Everything completes at once; the loader polls and never measures.

## Card

Commands: 0, 1, 2, 3, 6, 7, 8, 9, 12, 13, 16, 17, 18 (after 23), 23, in the states the
eMMC standard allows. CMD5, CMD8 and CMD55 in the idle state get no answer, and the
controller reports a time-out: with them the non-secure kernel boot loader asks for an
SDIO or SD card before it tries an MMC one. Anything else, a command in the wrong state, a read past the
end, a block length other than 512, a CMD6 that is not a write of byte 175 (erase group
size), 183 (bus width) or 185 (timing): a stop naming the command.

- OCR `0xC0FF8080`: powered up on the first CMD1, sector addressing.
- CID: a made-up card ("VEMMC0").
- CSD: structure 3, version 4, 512-byte blocks, capacity field saturated.
- EXT_CSD: sector count at 212-215 from the storage's size, revision 5, card type 3
  (26 and 52 MHz); bytes 175, 183 and 185 hold what CMD6 last wrote.
- The status word reports "ready for data" and the state the command found the card in.

The card reads straight from the installed storage. Whether the real console's eMMC
contents pass through the crypto engine at `0xE0070000` is still open
(`docs/STANDINS.md`, 9 and 31).
