# The motion sensor chip

An STM32F10x (a Cortex-M3 at 16 MHz) between the ARM and the sensors: an analogue gyroscope and accelerometer at its converter, an AK8975 compass on its I2C bus. It runs its own firmware from the update. The sources of what follows are in `docs/superpowers/specs/2026-12-24-motion-sensors-design.md`.

| Where | What |
|---|---|
| `src/cpu/cortexm` | the processor, with interrupt controller and SysTick |
| `src/hw/motion/stm32_*` | the chip's blocks |
| `src/hw/motion/motion_board` | the chip with its pins, power, reset, sleep, and a clock of its own |
| `motion_pose`, `motion_sensors`, `ak8975` | how the console is held, and what the sensors make of it |
| `src/firmware/motion_update` | the program out of the update, and the 64 KiB of flash |

## Its wires

| | |
|---|---|
| Supply | bit 7 of register `0xA2` of the syscon's power controller |
| Reset | the syscon's P6.3, low |
| SPI 1 (`0xE0A10000`) | the ARM asks, 59 bytes both ways; an answer is in the next frame |
| GPIO 0, pin 27 | high as the reset ends: start the program. Low is the chip's loader, which the update does not have: it does nothing until the next reset, and a frame for it stops the run. A console that restarts after a crash is there for some ms (`motion_chip_loader`) |
| GPIO 0, pin 28 | the chip's PC6 with a pull-up: low while it sleeps, high otherwise |

No interrupt goes to the ARM; its driver asks every 8 ms while a program listens.

`VitaMachine` keeps the chip on the syscon's clock and catches it up, with the syscon first, before anybody sees something of it: at both ends of a frame, before GPIO 0 is read, before the user moves the console, and otherwise when it is a millisecond behind. A chip that is off or asleep costs nothing.

With `--device-times` the chip also takes its time where a program waits for it, by the data sheet of the STM32F100xC to xE (table numbers of its
revision 7): the crystal is ready 2 ms after it is switched on (22, for one of 8 MHz; ours has 24), the internal oscillator after 2 us (24), the slow
one after 85 us (25) and the PLL after 200 us (27); a calibration of the converter takes 83 of its clocks; the program starts 2.5 ms after the supply is there
and not before (the reset's temporization), and goes on 3.6 us after what wakes it from STOP, or 5.4 us with the regulator in its low-power mode (26). Until
then it is asleep: a frame reads as `0xFF`. Without the option all of these are over at once.

## Flash

| At | What |
|---|---|
| `0x0200` | what the loader says: version, board, board type 7 |
| `0x3000` | the program: version 0x1010 in 3.65 |
| `0xF400`, `0xF800`, `0xFC00` | calibration blocks 2 (the compass, by the user), 1 (the compass) and 0 (the others) |

It is `motion_flash.bin` in the console's folder. `install` makes it; a new update replaces the program and leaves the calibration. Blocks 0 and 1 are ours: they say what our sensors do, have serial number 0 and are nobody's factory data. The accelerometer's numbers in block 0 are in sixteenths of a count, as the chip gives its samples; a console from before that was known gets the right block with its next `install` or `vitaemu-fw console motion`. The driver refuses to work without them. The chip writes flash itself when the user calibrates the compass, and with `--keep-writes` that is kept.

## How it is held

`Controls::Motion` says where the console shall be: pitch, roll and yaw in tenths of a degree, and whether it is shaken. It turns there at no more than 360 degrees a second, in steps of one scan of the converter (62.5 us), so that neither the PC's speed nor the slices change what the sensors feel. An input file can ask for a slower turn: `turn -40 in 5000`, where the script gives a new place every 10 ms. The movement gives the turn rate, the direction of gravity and that of the Earth's field, so the three sensors agree.

Flat on its back, screen up, a program gets an acceleration of (0, 0, -1).

Tested by `cortexm_*`, `motion_*` and, with the firmware, `motion_device_info`, `motion_samples`, `motion_sleep`, `motion_blocks` and `motion_slices`, in which the test is the ARM.
