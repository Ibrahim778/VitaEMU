# After 0xA9: NSKBL and the eMMC, from psp2

Date: 2026-12-22, from psp2 at 52e408546. Read, not run: every statement about the firmware here is
psp2's claim until a trace confirms it. For milestone 6 (SDIF). The register side of
pervasive is in [m4-stage4-research.md](m4-stage4-research.md), part B.

The psp2 update of 2026-12-22 itself has nothing new about the boot or the SoC. In it
`FW_IS_400` is now `FW_DEBUG` and `FW_DEVKIT` is `FW_TYPE_TOOL`: 3.65 takes the
`!FW_DEBUG` side of each conditional.

## Blockers for the SDIF stage (STANDINS 39)

From reading `src/hw/emmc/card.cpp` against psp2; not run. NSKBL builds SceSdif itself (`nskbl/CMakeLists.txt:205`).

1. **Probing.** NSKBL identifies the card before treating it as eMMC (`mmc.c:811`, `card_cmd.c:164-230`): CMD0,
   CMD8 (argument `0xAA` on port 0) in the idle state, CMD5, then CMD55 (+ACMD41). It expects silence (command
   timeout) and then takes the device as MMC. Our card stops the run instead: CMD8 as "not selected", CMD5 and
   CMD55 as "not modelled". My inference: they should get no response.
2. **CMD6 `0x03AF0100`** (EXT_CSD byte 175, ERASE_GROUP_DEF = 1), sent after CMD7 and before CMD8. `card.cpp`
   accepts switches of bytes 183 and 185 only, so it stops.
3. NSKBL does read the generated CSD and EXT_CSD (CSD fields; EXT_CSD 136-154, 160, 168, 175, 196, 212-215, 221,
   224), which is row 39's "if anything turns out to read them". Zeros look harmless for the partition bytes.

## SDIF facts for after 0xA9

psp2's claims, from source identical in both copies. Paths under `sys/internal/driver/src/sdif/`.
Pervasive side: `Research/m4-stage4-research.md` part B.

- Bases (`sdif_regs.h:13`): port 0 `0xE0B00000` (eMMC), 1-3 at `0xE0C00000`, `0xE0C10000`, `0xE0C20000`. NSKBL's
  `sceSdifInit` (`sdif.c:750`) sets up ports 0-2.
- NSKBL polls (`sdif_internal.h:169-195`): spins until `+0x30` or `+0x32` is non-zero, then runs the handler
  (`sdif.c:1430`). The handler acknowledges bits separately (`+0x30` = 1, then `0x3A`), which suits the model.
- Reset (`sdif.c:490-518`): `+0x2F` = 1, poll; `+0x2E` = 14; wait `+0x24` bit 17 (only port 1 gives up); zero
  `+0x34..0x3A`; write `+0x30`, `+0x32` back and poll 0; `+0x34`/`+0x38` = 251 (port 2: 507), `+0x36`/`+0x3A` = 895.
- Power (`sdif.c:861-889`): only with `+0x24` bit 16 (card): `+0x29`, `+0x2C` = `0x8001`, poll bit 1, `+0x28` = 0.
  Empty ports 1 and 2 must read bit 16 clear.
- Clock: `+0x2C` divider, poll bit 1; `+0x28` bit 2 = high speed. Card reset writes `+0x2C` = `0x4001`.
  `+0x2C` bit 2 is set before each command and cleared after (not port 2).
- Error: after a command timeout the handler resets lines through `+0x2F` (2, 4) and clears `+0x32`.
- eMMC order: CMD0, 8, 5, 55 (probe), 0, 1, 2, 3 (RCA 1), 9, 7, 6 (175), 8, CMD16 512, then CMD6 `0x03B90100`
  (high speed) and `0x03B70200` (8-bit, `+0x28` bit 5) (`mmc.c:780-1175`). CMD13 status reads follow transfers.
- Reads: CMD17 for one sector; else CMD23 then CMD18 (`mmc.c:207-240`). 32-bit ADMA2 (`adma.c:317-354`):
  `+0x28` bits 3-4 = `0x10`, `+0x58` = table, `+0x0C` = `0x13` (one) or `0x33` (many).
- Delays in the boot loader are counted spin loops (`sdif.c` `sdifDelay`), not a timer.
- Entry: `nskbl/kbl_main.c:172-200`: eMMC with retries; SD card only if the boot parameter asks.
- Already in `src/hw/soc/sdif.cpp`: `+0x24/28/29/2C/2E/2F/30-3A/58` and 32-bit ADMA2. Missing: the ARM bus, empty
  ports 1 and 2, and the card behaviour above.
