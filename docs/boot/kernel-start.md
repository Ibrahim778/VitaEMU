# From 0xA9 to the kernel's threads

What happens on the 3.65 firmware after the last progress code of the boot loaders
([kernel-boot-loader.md](kernel-boot-loader.md)). **Seen** is from runs of the unmodified
firmware here; **psp2** and **wiki** are those sources' claims.

## In order

1. **The card (seen).** The non-secure kernel boot loader (NSKBL) sets up the SD
   controllers and asks the card on the first one whether it is an SD or SDIO card: CMD8
   and CMD55, CMD5, five tries each. An eMMC answers none of them. Then CMD0, 1, 2, 3, 9, 7, a CMD6 for the
   erase group size, CMD8 for the EXT_CSD, CMD16, and two more CMD6 for high speed and the
   8-bit bus ([sdif-emmc.md](../hardware/sdif-emmc.md)).
2. **os0 (seen).** It reads the partition table and the kernel's modules from os0, always
   with CMD23 and CMD18 through ADMA2. From here to the end of this page nothing writes
   to the card.
3. **Decryption (seen).** Every module is decrypted on the Cmep, by a secure module that
   secure_kernel loads for it (`kprx_auth_sm`). The ARM asks and the Cmep answers over the
   mailbox's second channel, each with an interrupt: about 190 messages each way
   ([cmep-io.md](../hardware/cmep-io.md), "Mailbox"). Core 3 takes the ARM's.
4. **`psp2bootconfig` (seen).** The first module of the kernel proper. It loads every
   module on its list before it starts the first: the card is not read again after that.
5. **The 13 core modules (seen)**, one after the other on core 0:

   | # | Module | What it does to the hardware |
   |---|---|---|
   | 1 | `SceSysmem` | |
   | 2 | `SceExcpmgr` | VFP interrupt registers `+0x100` of each core's page ([cortex-a9.md](../hardware/cortex-a9.md)) |
   | 3 | `SceKernelIntrMgr` | |
   | 4 | `SceKernelBusError` | |
   | 5 | `SceSystimer` | clears long timers 0-4 and word timers 0-6 ([timers.md](../hardware/timers.md)) |
   | 6 | `SceSblACMgr` | |
   | 7 | `SceKernelThreadMgr` | |
   | 8 | `SceKernelDmacMgr` | the interrupt gates of DMA controller 4 ([dmac.md](../hardware/dmac.md)) |
   | 9 | `SceSblSmschedProxy` | |
   | 10 | `SceSblAuthMgr` | |
   | 11 | `SceProcessmgr` | |
   | 12 | `SceIofilemgr` | |
   | 13 | `SceKernelModulemgr` | |

   The right-hand column names only the blocks that were new here. Which module makes an
   access is read from its place between two reports.
6. **Where the consoles part (seen).** The default one is a development kit and goes on to
   the kit's debug modules. The `--dip 32` one skips them and begins to use
   threads: `0x87` goes into the VFP interrupt registers' `+0x000` (by psp2 the thread
   manager's doing, when it switches threads), and core 3 sets long timer 5's limit.
7. **Threads (psp2).** The thread manager's alarm is long timer 5 with a limit and
   interrupt 141. Then `psp2bootconfig` starts the device modules: `lowio`, `syscon` (the
   ARM's first talk with the syscon) and the rest.

## What runs today

| Console | The run stops at | Instructions, all processors | Cmep | ARM |
|---|---|---|---|---|
| as generated | a read of `0xE5800040` by core 0: a block only development kits have | 125,456,783 | 28,268,582 | 97,188,201 |
| `--dip 32` | a read of `0xE0100000` by core 0: GPIO port 1, by the kernel's `lowio` | see `docs/hardware/timers.md`: its threads run, and no alarm has gone off yet | | |

On the first console the serial port says so: a line for `psp2bootconfig` and one for each
of the 13. The other prints nothing, and is known to have started them by the writes in
the table above and the `0x87`, which come in that order before its stop.

The stops are the emulator's limits, not the kernel's: it does nothing with either block
that a real console would refuse.

Tests, all on the real firmware, skipped without `VITAEMU_KEYS` and `VITAEMU_FW_365`:

- `kernel_starts`: the card gets no command but those above, the fourteen names in order,
  the stop. The text of the lines is the firmware's and is not in the test.
- `kernel_starts_silent`: the same commands, no character sent, the four writes in order,
  the stop.
- `skbl_repeatable`, `skbl_slice_16`, `skbl_slice_4096`, `skbl_fresh`, compared by
  `skbl_same_run`: the same end to the instruction, whatever the emulator's own settings.
  `skbl_slice_1` ends at `0xA9`, for time: a slice of one instruction is slow in a Debug
  build. Run by hand in Release on 2026-12-22, it reaches the same end with the same counts.
- `run_command_real_to_a9`: what `vitaemu run` prints of it.
