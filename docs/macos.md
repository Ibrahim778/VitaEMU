# On a Mac with Apple Silicon

How to build is in the [README](../README.md#build). This page says what the port does in its own
way, and what has been tried.

## What is different

| | Windows on x64 | A Mac with Apple Silicon | Where |
|---|---|---|---|
| Pages of the host | 4 KiB | 16 KiB. A page of the emulated RAM that is closed while the GPU's picture is drawn closes the three beside it. Whoever touches one of those waits a little longer; what a run does stays the same | `src/core/ram.cpp`, `ram_gate::grain()` |
| A touch of a closed page | An access violation, caught by a vectored handler | `SIGBUS` (`SIGSEGV` on Linux), caught by a signal handler that waits in the same way. Signals for other places go to the handler that was there before | `src/core/ram.cpp` |
| Eight pixels at a time | AVX2 and F16C | The same code, in NEON through SIMDe | `src/common/simd.h` |
| The lesser and the greater of two numbers | The second one if either is not a number | The same. Clang would make instructions of SIMDe's that differ for a signalling NaN, so `simd.h` has its own | `src/common/simd.h` |
| A float that an int cannot hold, or that is not a number, made an int | The least int | The nearest int, or 0 if it is not a number. The PSP's graphics engine reads the level of a texture and a vertex's colour from numbers the guest chooses, so it looks at them first | `src/hw/psp/ge_draw.cpp`, `src/hw/gpu/texture.cpp` |
| The video decoder | SSE2 | The same code, in NEON through SIMDe | `src/video/h264` |
| Products and sums | Two steps, each rounded | An ARM compiler makes one of them, with other last bits. `-ffp-contract=off` forbids it | `CMakeLists.txt` |
| The window | Win32, on a thread of its own | Cocoa, on the program's first thread, as macOS demands; the emulator goes on another one | `tools/vitaemu/window_mac.mm` |
| Sound | waveOut | AudioQueue | `tools/vitaemu/speaker.cpp` |
| Translated code | Pages that may be written and run | macOS lets a thread do one or the other at a time. Unicorn sees to that itself | Unicorn's `tcg-apple-jit.h` |

## What has been tried

On an M3 Pro with macOS 27.3 and Apple clang 21, on 25 December 2026:

- The build, and all 1,086 tests: none fails, and the 105 that need firmware and keys skip themselves.
- `vitaemu-psp --window` with two of the tests' programs, the colour bars and the turning cube: 599 pictures in 10 seconds.
  Without the window the cube makes 592 a second.

- A start of firmware 3.60 (build 567072) with its own window: the home screen comes within 20 seconds of the console's
  clock. Starting takes 1 to 2.6 seconds for each of those, the idle home screen about 0.6.

Not tried yet: firmware 3.65, sound, the keys, sleep, and most applications.

## The window

The keys are the README's, by their place on the keyboard: on a French one, the left stick is where W, A, S and D
are on an American one. Backspace is the key that Apple calls delete. On a trackpad, two fingers
turn the console, and Control with a drag tilts it like the right button. Command-Q closes the window, which ends the run.

## Under a debugger

lldb stops at each touch of a closed page before the program sees it. To let them through:

```
settings set platform.plugin.darwin.ignored-exceptions EXC_BAD_ACCESS
process handle SIGBUS -n false -p true -s false
```

The hardened runtime must stay off if the program is signed: it lets a program have one place for
translated code, and VitaEMU has one for each of the four ARM cores.

## Larger pages on another host

`-DCMAKE_CXX_FLAGS=-DVITAEMU_GATE_GRAIN=16384` closes pages in Apple's size on a host with smaller ones, to test that part there.
