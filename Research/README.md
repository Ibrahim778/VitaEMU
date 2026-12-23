# Research

Notes and sources behind the pages in `docs/`. Reference only: where one of these and the
running firmware disagree, the firmware wins, and `docs/` says so.

| File | What it is |
|---|---|
| `m3-second-loader-hardware.md`, `m3-secure-kernel-mepulator.md` | what `second_loader` and `secure_kernel` need from the hardware, read from psp2 (an AI-assisted reconstruction of the firmware's source, not in this repository) |
| `m4-kbl-inventory.md` | the same for the kernel boot loaders on the ARM |
| `m4-stage2-trace.md`, `m4-stage2-carry.md` | device accesses from `0x83` to `0x88`, and what stage 2 left for later |
| `m4-stage3-trace-default.txt`, `m4-stage3-trace-dip32.txt` | device accesses after `0x88` on the two kinds of test console, made with the throwaway change in `m4-stage3-probe.patch` |
| `m4-stage4-research.md` | what comes after `0xA7`: the memory at `0x77F00000`, pervasive `+0x110`, and what `0xA9` needs |
| `m5-emmc-from-the-arm.md` | the boot past `0xA9` in a throwaway copy, up to the 13 core kernel modules; made with the change in `m5-emmc-probe.patch` |
| `m5-syscon-research.md` | the syscon chip and its firmware: what the update holds, what is missing, the hardware it needs, and draft approaches |
| `m5-threads-research.md` | the kernel's threads, `lowio` and its syscon driver in a throwaway copy: timers, GPIO, I2C, where each step stops |
| `m6-sdif-from-psp2.md` | what NSKBL will ask of the eMMC and the SD host controllers after `0xA9`, from psp2; two things our card model would stop at |
| `wiki/` | pages of the henkaku wiki about the hardware, the boot and the low-level drivers: 11 pasted by the project owner, the others fetched on 2026-12-22 with the wiki owner's permission. The first line of each says which and from when |

**What is not here, on purpose.** No key, seed, IV or modulus values and no firmware. The
wiki's Keys page consists of such values, so it is left out; the tools read them from the
user's own files at run time. In the wiki pages, long strings of bytes (captured
packets, scripts hardcoded in the firmware, digests) are replaced by "(bytes left out)", and in the traces what the
firmware printed is left out. Check a new file for the same before adding it.
