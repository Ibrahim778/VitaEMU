#!/bin/sh
# Builds a faster vitaemu on a Mac: built to record, run once, and built again with what the run showed. It does the same as
# mac-build.sh's, in about a tenth less time. The run is the first 40 seconds of a console's start on the machine's own clock,
# and leaves the console as it was. All options go to `vitaemu run`, so name a console and its storage as usual:
#   tools/mac-fast-build.sh --console <dir> --image <file>
# With --window it can be used meanwhile, with --input <file> it is; --seconds <n> has it go on for longer. The more of what the
# console is for turns up, the better. The result is build-mac-<processor>-fast/vitaemu. After a change of the source, run
# the script again.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
export VITAEMU_BUILD="${VITAEMU_BUILD:-$root/build-mac-${VITAEMU_ARCH:-$(uname -m)}-fast}"
case "$VITAEMU_BUILD" in *[[:space:]:]*) echo "this needs a path without a space: name one in VITAEMU_BUILD" >&2; exit 1 ;; esac
seconds="--seconds 40"
case " $* " in *" --keep-writes "* | *" --resume "*) echo "--keep-writes and --resume are not for the recorded run" >&2; exit 1 ;; esac
case " $* " in *" --console "*) ;; *) sed -n '2,9s/^# \{0,1\}//p' "$0" >&2; exit 1 ;; esac
case " $* " in *" --seconds "*) seconds= ;; esac

echo "Building to record..."
VITAEMU_PROFILE=record "$root/tools/mac-build.sh" vitaemu
rm -rf "$VITAEMU_BUILD/record"
echo "Recording a run; this program is slower than the usual one..."
"$VITAEMU_BUILD/vitaemu" run "$@" $seconds || true  # its exit status says how far the start got
xcrun llvm-profdata merge -o "$VITAEMU_BUILD/vitaemu.profdata" "$VITAEMU_BUILD"/record/*.profraw
echo "Building with the record..."
VITAEMU_PROFILE=use "$root/tools/mac-build.sh" vitaemu
