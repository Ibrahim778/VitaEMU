#!/usr/bin/env python3
"""Opens the applications of a shop console one by one and says how each run ended.

    tools/try-apps.py tv|handheld --console <dir> --image <file> --out <new dir> [--only <name>]... [--jobs 3]

Each has a start of its own, so that one which stops the emulator takes no other with it. Nothing is written to the
console, and the network is the test one inside the emulator: Sony's servers are not reached. The keys are found as
vitaemu finds them (VITAEMU_KEYS). It leaves a picture, the log and the input of each, and sheet.png with all pictures
in the order of the list. Whether a picture is the right one is for a person to say.

The paths are those of 3.74's home screen as its first setup leaves it: another order of the icons needs other paths.
"""
import argparse
import concurrent.futures
import pathlib
import re
import struct
import subprocess
import sys
import time
import zlib

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILT = "build/Release/vitaemu.exe" if sys.platform == "win32" else "build-mac-arm64/vitaemu"
D, U, L, R = "down", "up", "left", "right"

# From where the focus is at first: on Friends on a PS TV. A handheld shows it with the first button, on the store.
APPS = {
    "tv": {
        "store": [U, L], "browser": [U], "power": [U, R],
        "trophies": [L], "friends": [], "messages": [R], "party": [R, R],
        "ps4-link": [D, L], "videos": [D], "music": [D, R],
        "photos": [D, D, L], "email": [D, D], "calendar": [D, D, R],
        "content-manager": [D, D, D, L], "parental-controls": [D, D, D], "settings": [D, D, D, R],
    },
    "handheld": {
        "welcome-park": [D, L], "store": [D], "browser": [D, R],
        "trophies": [D, D, L], "friends": [D, D], "messages": [D, D, R], "party": [D, D, R, R],
        "ps4-link": [D, D, D], "parental-controls": [D, D, D, R],
        "videos": [D] * 4, "music": [D] * 4 + [R], "photos": [D] * 4 + [R, R],
        "email": [D] * 5, "calendar": [D] * 5 + [R], "content-manager": [D] * 5 + [R, R], "near": [D] * 5 + [R] * 3,
        "ps3-remote-play": [D] * 6, "settings": [D] * 6 + [R],
    },
}

MENUS = {"power"}  # opens at once, and a further button would switch the console off


def steps(profile, name):
    """The input, and when the picture is taken, in milliseconds of the console's clock."""
    out = []
    at = 19000
    if profile == "handheld":  # its lock screen is peeled off, from the top right corner
        out += [f"{16000 + 30 * n} touch {920 - 64 * n} {70 + 31 * n}" for n in range(13)] + ["16390 lift"]
        at = 18500
    for key in APPS[profile][name]:
        out.append(f"{at} push {key}")
        at += 600
    out.append(f"{at + 200} push cross")  # its start page
    # The first only shows the focus on the start page, the second begins.
    if name not in MENUS:
        out += [f"{at + 6000} press cross", f"{at + 6300} release cross"]
        out += [f"{at + 9500} press cross", f"{at + 9800} release cross"]
    return "\n".join(out) + "\n", at + 24000


def run(args, name):
    base = args.out / name
    script, end = steps(args.profile, name)
    base.with_suffix(".txt").write_text(script)
    command = [str(args.vitaemu), "run", "--console", str(args.console), "--image", str(args.image), "--network", "test",
               "--seconds", str(end // 1000 + args.longer), "--input", str(base.with_suffix(".txt"))]
    if args.profile == "tv":
        command += ["--retail-tv", "--pretend-hdcp", "--hdmi", str(base.with_suffix(".png"))]
    else:
        command += ["--retail-handheld", "--retail-network", "--picture", str(base.with_suffix(".png"))]
    began = time.monotonic()
    with base.with_suffix(".log").open("w") as log:
        try:
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            code = None
    said = base.with_suffix(".log").read_text(errors="replace")
    stop = re.search(r"^stopped .*|^error: .*", said, re.M)
    if stop:
        state = stop.group(0)[:170]
    elif code is None:
        state = f"no end after {args.timeout} s"
    elif code:
        state = f"ended with {code}"
    elif "the console is off" in said or "the console sleeps" in said:
        state = "the console went off"
    elif not base.with_suffix(".png").exists():
        state = "dark"
    else:
        state = "ran"
    return name, state, time.monotonic() - began


def small(path, step):
    """Every `step`th point of an RGB or RGBA picture as vitaemu writes it: rows of RGB, and how wide they are."""
    data = path.read_bytes()
    at, packed, width, kind = 8, b"", 0, 0
    while at < len(data):
        size, what = struct.unpack(">I4s", data[at:at + 8])
        if what == b"IHDR":
            width, _, depth, kind, _, _, _ = struct.unpack(">IIBBBBB", data[at + 8:at + 21])
            if depth != 8 or kind not in (2, 6):
                raise ValueError(f"{path}: another kind of picture")
        elif what == b"IDAT":
            packed += data[at + 8:at + 8 + size]
        at += size + 12
    each = 3 if kind == 2 else 4
    plain = zlib.decompress(packed)
    line = width * each + 1
    rows = []
    for y in range(0, len(plain) // line, step):
        if plain[y * line]:
            raise ValueError(f"{path}: a filtered picture")
        row = plain[y * line + 1:(y + 1) * line]
        out = bytearray(3 * len(range(0, width, step)))
        for c in range(3):
            out[c::3] = row[c::each * step]
        rows.append(bytes(out))
    return rows


def sheet(out, names, step, columns=3):
    pictures = {n: small(out / f"{n}.png", step) for n in names if (out / f"{n}.png").exists()}
    if not pictures:
        return
    first = next(iter(pictures.values()))
    empty = [b"\x60\x00\x00" * (len(first[0]) // 3)] * len(first)  # a dark red one: there is none
    rows = []
    for n in range(0, len(names), columns):
        group = [pictures.get(name, empty) for name in names[n:n + columns]]
        group += [[bytes(len(first[0]))] * len(first)] * (columns - len(group))
        rows += [b"\x00" + b"\xff\xff\xff\xff\xff\xff".join(line) for line in zip(*group)]
        rows += [b"\x00" + b"\xff" * (len(rows[-1]) - 1)] * 2
    part = lambda what, data: struct.pack(">I", len(data)) + what + data + struct.pack(">I", zlib.crc32(what + data))
    head = struct.pack(">IIBBBBB", (len(rows[0]) - 1) // 3, len(rows), 8, 2, 0, 0, 0)
    (out / "sheet.png").write_bytes(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", head) +
                                    part(b"IDAT", zlib.compress(b"".join(rows))) + part(b"IEND", b""))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("profile", choices=APPS)
    p.add_argument("--console", type=pathlib.Path, required=True)
    p.add_argument("--image", type=pathlib.Path, required=True)
    p.add_argument("--out", type=pathlib.Path, required=True)
    p.add_argument("--only", action="append", metavar="NAME")
    p.add_argument("--jobs", type=int, default=3)
    p.add_argument("--longer", type=int, default=0, help="more seconds before the picture")
    p.add_argument("--timeout", type=int, default=300, help="seconds of the PC's clock for one run")
    p.add_argument("--vitaemu", type=pathlib.Path, default=ROOT / BUILT)
    args = p.parse_args()
    names = args.only or list(APPS[args.profile])
    if unknown := [n for n in names if n not in APPS[args.profile]]:
        p.error(f"no application is called {unknown[0]}; there are: {', '.join(APPS[args.profile])}")
    args.out.mkdir(parents=True, exist_ok=True)
    if any(args.out.iterdir()):
        p.error(f"{args.out} has something in it")
    states = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for done in concurrent.futures.as_completed([pool.submit(run, args, n) for n in names]):
            name, state, took = done.result()
            states[name] = state
            print(f"{name:18} {took:4.0f} s  {state}", flush=True)
    sheet(args.out, names, 2)
    (args.out / "result.txt").write_text("".join(f"{n}: {states[n]}\n" for n in names))
    print(f"{sum(s == 'ran' for s in states.values())} of {len(names)} ran to the end; look at {args.out / 'sheet.png'}")
    return 0 if all(s == "ran" for s in states.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
