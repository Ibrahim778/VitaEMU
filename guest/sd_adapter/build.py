"""Makes src/machine/adapter_driver_code.h of driver.c, with VitaSDK's compiler.

The result is in the repository, so that VitaEMU itself builds without VitaSDK. The test
adapter_driver_source fails when driver.c is a newer one than the code.
"""

import argparse
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
RESULT = HERE.parents[1] / "src" / "machine" / "adapter_driver_code.h"
WORDS_PER_ROW = 8

COMPILER_OPTIONS = [
    "-std=c11",
    "-mcpu=cortex-a9",
    "-mthumb",
    "-mfloat-abi=soft",
    "-Os",
    "-fPIE",
    "-ffreestanding",
    "-fno-tree-loop-distribute-patterns",
    "-fno-stack-protector",
    "-Wall",
    "-Wextra",
    "-Wno-strict-prototypes",
    "-nostdlib",
    "-nostartfiles",
    f"-Wl,-T,{HERE / 'link.ld'}",
    "-Wl,--build-id=none",
    "-Wl,-z,max-page-size=4",
    "-Wl,--no-warn-rwx-segments",
]

HEADER = """\
// Made by guest/sd_adapter/build.py from driver.c, which is there. Do not change it here.
#pragma once

#include <cstdint>

namespace vitaemu {{

inline constexpr char kAdapterDriverSource[] = "{source}";
// clang-format off
inline constexpr std::uint32_t kAdapterDriver[] = {{
{rows}
}};
// clang-format on

}}  // namespace vitaemu
"""


def compiled(source: Path, tools: Path) -> bytes:
    """The driver's code, made up to whole words."""
    with tempfile.TemporaryDirectory() as scratch:
        elf = Path(scratch, "driver.elf")
        image = Path(scratch, "driver.bin")
        subprocess.run([tools / "arm-vita-eabi-gcc", *COMPILER_OPTIONS, "-o", elf, source], check=True)
        subprocess.run([tools / "arm-vita-eabi-objcopy", "-O", "binary", elf, image], check=True)
        code = image.read_bytes()
    return code + bytes(-len(code) % 4)


def header(source: bytes, code: bytes) -> str:
    words = [f"0x{int.from_bytes(code[at:at + 4], 'little'):08X}," for at in range(0, len(code), 4)]
    rows = ["    " + " ".join(words[at : at + WORDS_PER_ROW]) for at in range(0, len(words), WORDS_PER_ROW)]
    return HEADER.format(source=hashlib.sha256(source).hexdigest(), rows="\n".join(rows))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "tools",
        nargs="?",
        type=Path,
        default=Path(os.environ.get("VITASDK", "C:/vitasdk"), "bin"),
        help="the folder of VitaSDK's programs (default: bin in VITASDK)",
    )
    tools = parser.parse_args().tools
    driver = HERE / "driver.c"
    code = compiled(driver, tools)
    source = driver.read_bytes().replace(b"\r\n", b"\n")
    RESULT.write_text(header(source, code), encoding="utf-8", newline="\n")
    print(len(code), "bytes")


if __name__ == "__main__":
    main()
