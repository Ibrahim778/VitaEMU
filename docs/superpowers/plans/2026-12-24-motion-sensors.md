# Motion sensors: plan

**Goal:** a program that asks for motion gets a console that lies still and that the user can tilt, turn and shake; the sensor chip runs its own firmware.

**Spec:** `docs/superpowers/specs/2026-12-24-motion-sensors-design.md`. Section numbers below are the spec's.

## Global constraints

- No Sony code, firmware bytes, strings of the firmware or key bytes in the repository, tests, logs or messages. Addresses, sizes, versions and counts may be named. Tests of the firmware read it from the user's files and are skipped without them. The chip's decoded program is never written to disk.
- psp2 is read for facts; no code or data of it is copied. Nor is any of ST's library or of another emulator.
- No silent tolerance: an unknown instruction, register, bit or pin stops the run, with the chip's address and no contents.
- Calibration blocks are ours, with serial number 0. Nothing is signed or forged.
- One host thread, repeatable: neither host time nor the slices change a result.
- Each assumption has its row in `docs/STANDINS.md`. Each test is seen to fail once with the code broken.

## Stages

Stage 0 is the common ground; 1 to 4 share no file after it and are built at the same time, each on its own branch from `motion`; 5 joins them.

- [x] **0. Shared headers.** `Controls::Motion`, 18 processors in `Diagnostics`, more than one of them apart, the headers of all parts with empty bodies, four test files with their lists in `CMakeLists.txt`.
- [x] **1. Processor** (sections 1-3). `src/cpu/cortexm/`, `tests/tests_cortexm.cpp`, list `cortexm_tests`.
- [x] **2. Peripherals and pins** (sections 4, 6, 7). `src/hw/motion/stm32_*`, `motion_board.*`, `tests/tests_motion_chip.cpp`, list `motion_chip_tests`. Blocks are tested through `MotionBoard::bus()` without a program.
- [x] **3. Pose, sensors, compass, calibration** (sections 5, 8, 9). `src/hw/motion/{motion_pose,motion_sensors,ak8975,motion_calibration}.*`, `tests/tests_motion_sensors.cpp`, list `motion_sensors_tests`.
- [x] **4. Package, console folder, window, script** (sections 1, 9, 10). `src/firmware/motion_update.*`, `installer.*`, `src/console/`, `src/machine/input_script.*`, `tools/vitaemu/window.cpp`, `tests/tests_motion_update.cpp`, list `motion_update_tests`.
- [x] **5. Together** (sections 6, 7, 10, 11). `VitaMachine`, `ErnieBoard`, GPIO0 ports 27 and 28, sleep, `docs/hardware/motion.md`, STANDINS, README, `tests/tests_motion.cpp`.

**Done when** the driver finds the chip in a whole boot, a program sees gravity turn with the console, and both suites pass with and without the firmware.
