# Research

Notes and sources behind the pages in `docs/`. Reference only: where one of these and the
running firmware disagree, the firmware wins, and `docs/` says so.

| File | What it is |
|---|---|
| `m3-second-loader-hardware.md`, `m3-secure-kernel-mepulator.md` | what `second_loader` and `secure_kernel` need from the hardware, read from psp2 (an AI-assisted reconstruction of the firmware's source, not in this repository) |
| `m4-kbl-inventory.md` | the same for the kernel boot loaders on the ARM |
| `m4-stage2-trace.md`, `m4-stage2-carry.md` | device accesses from `0x83` to `0x88`, and what stage 2 left for later |
| `m4-stage3-trace-default.txt`, `m4-stage3-trace-dip32.txt` | device accesses after `0x88` on the two kinds of test console, made with the throwaway change in `m4-stage3-probe.patch` |
| `wiki/` | pages of the henkaku wiki, as pasted by the project owner |

**What is not here, on purpose.** No key, seed, IV or modulus values and no firmware. The
wiki's Keys page consists of such values, so it is left out; the tools read them from the
user's own files at run time. In the two Ernie pages, captured packets and scripts
hardcoded in the firmware are replaced by "(bytes left out)", and in the traces what the
firmware printed is left out. Check a new file for the same before adding it.
