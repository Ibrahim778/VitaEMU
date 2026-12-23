# Carried from milestone 4 stage 1 into the stage 2 plan
From the final review's triage (2026-12-22). Details: git history of `m4-stage1`.

Must do in stage 2
- Stale translated code (STANDINS 63, confirmed by a probe on 2026-12-22: alias rewrite and Cmep rewrite both ran old code, even after ICIALLU; same-address rewrite was right). The cache-maintenance hook must invalidate both scratch addresses on every core; `--arm-fresh`. The design's sentence "a core's own writes are handled by Unicorn already" is wrong for the alias.
- Stuck wait: a busy processor that does not poll masks another's stuck wait without limit. Review `kPollGap` and "read-only device work looks like a wait" with four cores.
- `VitaMachine::run` cannot return with a recurring event that wakes nobody (reachable once timers exist).
- Label `recent` device accesses and Cmep stops with the processor.
- wfe/sev; cores 1-3 out of reset (STANDINS 52, 59); assert the digest in `skbl_repeatable`; `stopped_beyond_83` and `run_command_real_to_83` change when pervasive +0x300 exists.
- Decide what the ARM may read of the shared pervasive block (calibration words read 0 for it too).

Smaller
- `vitaemu` ignores unknown options (a typo like `--untill` exits 0); option parsing inconsistent; `--max-instructions -1` accepted.
- `--until`: a loader failure is not mentioned; "second_loader reported success" prints after the ARM's stop.
- Stale `running` flags after `run`; `ArmCore` header silent on an interrupt entered after Budget; IT-block remainder executes before a stop; `open()` throwing in `reset()` leaves no core; `peek(0x4)`; TLBLR ignores NSACR.TL; event time can go backwards on a mid-slice clock change; `static_assert` on Diagnostics channel/processor counts.
- Tests: `tests_arm.cpp` `<= 2` assertion, untested `c7,c8,2..7`, interrupt/reset/AFE paths (stage 3), `pl310_control_only` cannot tell storage from a constant, `print_stop` may log UART data bytes on failure.
- `apply.cmake` does not remove untracked files and trusts HEAD to be the pinned commit.
