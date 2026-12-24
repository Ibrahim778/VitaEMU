# A development kit and its PC

`vitaemu-kit` is the PC's end of an emulated development kit. It speaks DECI4P over the port that `vitaemu run --kit-port` opens
([hardware/debug-sdio.md](hardware/debug-sdio.md)). It is not Sony's software and does not replace it: no debugger, no
profiler, no package installer.

```
vitaemu run --console <dir> --image <img> --window --kit-port 8550
vitaemu-kit console --port 8550
vitaemu-kit run --port 8550 --dir <folder> [--write] host0:/eboot.bin [arguments]
```

The console has to be in development mode, as `vitaemu console new` makes it (not with `--release`). One tool at a time can be
connected.

## What works, and what the kit refuses

| | |
|---|---|
| Text of the kernel and of programs (`console`) | works |
| The PC's folder as `host0:` | works: the kit looks files up in it and reads them |
| Starting a program made with VitaSDK | **the kit refuses: it is not activated** |

A program made for development carries an authority number that begins with `0x2F`. Before such a program is loaded, the kit's secure
kernel looks whether the kit is activated (bit 0 of key slot 0x517), and if not, answers 0x800F0B3A. The program loader passes it
to the PC as 0x30019, and `vitaemu-kit run` says so:

```
host0:/eboot.bin: not started: the kit is not activated: it starts no programs made for development (0x30019)
```

It was tried with a program built by VitaSDK's tools (`vita-elf-create`, `vita-make-fself -s`) on firmware 3.65. The kit had read the file
from the PC by then, and refused it after the check of its header, as a real kit without an activation would.

An activation is made by Sony for one kit. This emulator makes none and does not pretend that there is one, and it has no
switch that skips the check. So what follows the start of a program (its text, its files, its result, ending it) is written to the
packets' format and tested against a kit made of packets; no real kit's answer has been seen.

## `run`

The tool waits for the console, starts the kit's file service and program loader, and asks for the program as soon as both have
started. The program's folder is its `app0:`. Everything after the program's name goes to the program. Its text goes to the
standard output, and what the tool itself has to say to the error output. The tool ends with the program's result, or with 1 if the
program did not start, was killed, or the console went away. Ctrl+C ends the program first.

## `host0:`

| | |
|---|---|
| Which files | those under `--dir`, no others: no `..`, no drive, no link that leads out, no name that Windows takes for a device or changes (a dot or space at its end) |
| Changing them | only with `--write`. Otherwise the kit gets "read-only file system" |
| Upper and lower case | as Windows sees them |
| Times | when a file was last changed, for all three; only that one can be set |
| Open at a time | 64 files and folders |
| Renaming | not onto a file that is there |

## The packets

Everything has the 16 bytes of a DECI4P header in front. Protocols are "there" when the kit names them, but the PC must start the files, the
loader and the programs' text by DCMP's "start"; before that they take packets and answer nothing.

**Files, `0x11100`** (second number `0x11000`). The kit asks: code (32 bits), number (16 bits), a zero (16 bits), then the request. The answer has the same
code and number; the code `0xFFFFFFFF` says that the PC does not know the request. A result is 0, or `0x11000` and Linux's number of the error. Names
are a length with the zero at their end, then the characters, filled up to four bytes. A file's state is 48 bytes: mode (`0x8000` file, `0x4000` folder, `0x100`
read, `0x80` write), device, number, size, and three times in microseconds since the year 1.

| Code | Request | Request's fields | Answer, after the result |
|---|---|---|---|
| 4 | open | flags, mode, name | number, state |
| 6, 0x16 | close file, folder | number | |
| 8 | read, up to 4 MiB | number, 0, offset (64), size | pieces of 64 KB at most: 0, how many and which (16 each, from 1), size, data |
| 0xA | write, up to 64 KB | number, flags, offset (64), size, data | nothing at all if flag 2 (more follows) is set |
| 0xC, 0xE | state of an open file, of a name | number; name | state |
| 0x10 | make a folder | mode, name | 0, state |
| 0x12, 0x20 | remove a folder, a file | name | |
| 0x14 | open a folder | name | number |
| 0x18 | next of a folder | number, count, size | 13 words, count (0 at the end), size, state and name |
| 0x1A, 0x1C | set the length | number, 0, length (64); length, name | |
| 0x1E | rename | both names | 0, state |
| 0x26 | create | flags, mode, name | 0, state |
| 0x28, 0x2A | set times | number, which, state; which, 0, state, name | |
| 0x2C | translate a path | two names | not done here: the kit takes the path as it is |

**Programs, `0x24000`.** Flags or the command answered (8 bits), command (8 bits), a zero (16 bits). An answer has the command's number and one, then the result (0: done).

| Command | Fields |
|---|---|
| 0 start | attributes, 0, priority, stack, count of arguments; the path and the arguments, as names; then 0x814 bytes for the application manager: their size, a file list at 4, `app0:` at 0x404 |
| 1 its answer | result, process, ... |
| 4 end, 5 its answer | process; result, process |
| 0x81 notice: ended | process, result, time |
| 0x82 notice: killed | process, time |
