# Unicorn, as VitaEMU builds it

The ARM cores (`src/cpu/arm`) are run by [Unicorn](https://github.com/unicorn-engine/unicorn),
which is the translator of QEMU 5.0.1 as a library. It is not stored here. CMake fetches
commit `7c5db94191defc1e04a4f66f4eb1220903cba837` (2026-02-17, reports version 2.1),
builds it for ARM only as a static library, and before building runs `apply.cmake`,
which puts the checkout back to that commit and applies every `*.patch` in this
directory in name order (`git apply`). Running it again gives the same tree.

Unicorn is GPL-2.0, and so are these patches.

Only `src/cpu/arm` includes `<unicorn/unicorn.h>`, and nothing outside the patches uses
Unicorn's private headers: what VitaEMU needs beyond the stock API is added by a patch
as a named function, declared in `include/unicorn/unicorn.h`.

## Patches

### 0001-system-mode.patch

Stock Unicorn runs user-level code: it starts an ARM CPU in the non-secure world, and a
guest exception (undefined instruction, `svc`, `smc`, an abort, an interrupt) ends the
run or goes to a host hook; nothing reaches the guest's vectors. There is no way to
drive the interrupt inputs.

| Function | What it does |
|---|---|
| `uc_err uc_vita_system(uc_engine*)` | Puts the instance in system mode, once, before the first run: guest exceptions are delivered to the guest's own vectors, as upstream QEMU does, and the CPU is in the secure world (SCR.NS clear). |
| `uc_err uc_vita_set_line(uc_engine*, int line, int level)` | Raises or lowers IRQ (`line` 0) or FIQ (`line` 1). Level-sensitive. |

Files changed:

- `include/unicorn/unicorn.h`: the two declarations.
- `include/uc_priv.h`: the mode flag and the two per-architecture entry points in `struct uc_struct`.
- `uc.c`: the two public functions.
- `qemu/target/arm/unicorn_arm.c`: the ARM side of both: clear SCR.NS and rebuild the
  translation flags; `cpu_interrupt` / `cpu_reset_interrupt` for the two lines.
- `qemu/accel/tcg/cpu-exec.c`: in system mode `cpu_handle_exception` does what upstream
  QEMU's does (the CPU's `do_interrupt`), before Unicorn's own handling.

### 0002-arm-state-exit-checks.patch

A fix. Unicorn runs a Thumb `it` and its block as one piece: while it translates
them it sets `uc->no_exit_request`, which leaves out the checks that let a stop request
take effect after a code hook or a memory access. Only the Thumb translator ever
assigns that flag. After a Thumb block that ends inside an IT block (`it eq; bxeq lr`
back to an ARM-state caller, or an ARM-state vector translated next) it stayed set, and
the ARM code was translated, and cached, with no exit checks: a stop took effect only at
the end of a translation block, so an instruction count overran and a stop made inside a
device access did not hold.

- `qemu/target/arm/translate.c`: `disas_arm_insn` clears the flag (ARM state has no IT blocks).

### 0003-halted.patch

| Function | What it does |
|---|---|
| `uc_err uc_vita_halted(uc_engine*, int *halted)` | Whether the CPU is halted by `wfi`. Meaningful right after `uc_emu_start` returns: a halt ends the run, and the next `uc_emu_start` clears it. |

- `include/unicorn/unicorn.h`: the declaration. `uc.c`: the function (it reads `CPUState.halted`).

## Changing a patch

Work in a clone of Unicorn at the pinned commit, apply the patches, edit, and write
`git diff` back to the patch file. The next configure applies the patches again when
any of them changed or one was added (`CMakeLists.txt` puts a hash of them in the patch
command). The patch files must keep LF line ends
(`.gitattributes` here says so), so that `git apply` sees them as they were written.
