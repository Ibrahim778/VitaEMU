# The boot past 0xA9: a throwaway trace, 2026-12-22

From a copy of `025526f` changed by [m5-emmc-probe.patch](m5-emmc-probe.patch), on 3.65, with
the default console and with one made with `--dip 32`. The code was a quick trial: no tests,
nothing kept. **Seen** is from the runs, **psp2** and **wiki** are those sources' claims.

## In order

1. **The eMMC (seen).** With SDIF 0 on the ARM's bus, empty ports 1 and 2, seven more
   pervasive words, and a card that does not answer CMD5, CMD55 and an idle CMD8, NSKBL
   identifies the card as [m6-sdif-from-psp2.md](m6-sdif-from-psp2.md) describes, switches
   byte 175, turns on high speed and 8 bits, and reads os0 with CMD23 and CMD18 through ADMA2.
   No write, no single-sector read.
2. **The mailbox (seen).** The first module has to be decrypted on the Cmep. SKBL then uses
   the second to fourth words of the mailbox, which we do not model:

   | | Cmep's side | ARM's side |
   |---|---|---|
   | `+0x04` to `+0x0C`, Cmep to ARM | sets | a write clears its ones; interrupt 201 for `+0x04` (seen); 202 and 203 a guess |
   | `+0x14` to `+0x1C`, ARM to Cmep | a write clears its ones; interrupts 9 to 11 | a write sets its ones (psp2) |
   | `+0x44` to `+0x4C` | clears the Cmep's own words (guess) | |
   | `+0x54` to `+0x5C` | | clears the ARM's own words (psp2) |

   By the same pattern `+0x40` clears word 0 for the Cmep, which would explain the write
   secure_kernel makes there at start.
3. **The modules (seen).** The secure module for kernel modules (`kprx_auth_sm`) runs on our
   Cmep with no further change. `psp2bootconfig` starts, loads the kernel's modules, and
   starts the first of them. Without the probe the run ends there: a write to `0xE3320100`
   after the memory manager, the first of the 13, has reported and before the second one, the
   exception manager, does; after about 123 million instructions.
4. **The 13 core modules (seen, with the probe).** All of them report a good start when the
   registers below are plain storage. That says what is touched, not what is needed.

   | Block | Used |
   |---|---|
   | `0xE3320000` to `0xE3323000` | VFP interrupt registers, a page for each core (psp2, wiki): `+0x100` and `+0x000` written by the exception and thread managers |
   | `0xE20B1000` to `0xE20B5000`, `0xE20B7000` to `0xE20BD000` | long and word timers: set up |
   | `0xE0400000` | DMAC 4, 16 channels: set up |
   | interrupt controller `+0x200` on | set-pending: read by the thread manager |
5. **Where the two consoles part (seen).** The default one starts the development kit's debug
   modules and waits for ever on `0xE5800108`, in a block only kits have. The `--dip 32` one
   does not, and gets to programming long timer 5's limit while it runs, from core 3: the
   thread manager's alarm (interrupt 141, psp2 and wiki).

## Without the catch-all

Three more runs replaced the probe with an exact list: the writes in the table above and no
others. The default console then ends at a read of `0xE5800040` after `psp2bootconfig` and the
13 have reported (125.5 million instructions), the `--dip 32` one at the same timer limit as
before. The set-pending read above comes later: the 13 do not need it.
Traces of these runs also showed:

- Pervasive `+0x118` is never touched; `+0x110` and `+0x114` are written with `0x200`.
- Core 3 takes interrupt 201 once for each of 190 messages. Words 2 and 3 of the mailbox
  carry nothing: each side clears its own with all ones, and the ARM writes 0 to `+0x18` and
  `+0x1C`.
- `psp2bootconfig` loads every module before it starts the first (seen: no eMMC read after
  the first start). It starts threads after the 13th (psp2).
- `--arm-fresh` gives the same instruction count, in 25 seconds against 6. A slice of 1 did
  not finish in 60 seconds.

## Next, from psp2

After threads run, `psp2bootconfig` starts the device modules: `lowio`, then `syscon`, the
ARM's first talk with the syscon.

## A trap

MSBuild does not notice changed headers in sources under the Windows temporary folder. A
trial copy there must be rebuilt whole each time, or classes disagree about their layout.
