#!/bin/sh
# Makes a retail console the first time, and starts it in a window. Further options go to vitaemu run.
#   VITAEMU_KEYS=<key directory> tools/run-retail.sh [options]
# Expects Sony's three packages in $VITAEMU_DATA (../vitaemu-build), where the console is kept as well:
#   PSVUPDAT.PUP, sony/systemdata/PSP2UPDAT.PUP (fonts) and sony/preinst/PSP2UPDAT.PUP (pd0)
# The programs are those of tools/mac-build.sh, with the vitaemu of tools/mac-fast-build.sh if there is one.
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
data=$(cd "${VITAEMU_DATA:-$root/../vitaemu-build}" && pwd)
at=${VITAEMU_CONSOLE:-$data/retail}
programs=${VITAEMU_PROGRAMS:-$root/build-mac-$(uname -m)}
vitaemu=$programs-fast/vitaemu
[ -x "$vitaemu" ] || vitaemu=$programs/vitaemu
: "${VITAEMU_KEYS:=$data/keys-boot1}"
export VITAEMU_KEYS
if [ ! -f "$at/emmc.img" ]; then
    mkdir -p "$at"
    [ -f "$at/console/console.json" ] || "$programs/vitaemu-fw" console new "$at/console" --retail
    "$programs/vitaemu-fw" console card "$at/console" on
    "$programs/vitaemu-fw" install "$data/PSVUPDAT.PUP" --console "$at/console" --image "$at/emmc.img" \
        --system-data "$data/sony/systemdata/PSP2UPDAT.PUP" --preinst "$data/sony/preinst/PSP2UPDAT.PUP"
fi
exec "$vitaemu" run --console "$at/console" --image "$at/emmc.img" --retail-handheld --window --keep-writes "$@"
