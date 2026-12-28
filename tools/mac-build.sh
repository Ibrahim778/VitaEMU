#!/bin/sh
# Builds VitaEMU on a Mac, in build-mac-<processor>/, or in ~/Library/Caches/VitaEMU if the path to that has a space
# in it, or in the directory VITAEMU_BUILD names. The programs are for this Mac's processor;
# VITAEMU_ARCH=x86_64 makes ones for Intel's, which an Apple silicon Mac runs with Rosetta 2, much more slowly.
# Needs Xcode's command line tools, cmake, ninja and git.
#   tools/mac-build.sh [target]...
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
arch="${VITAEMU_ARCH:-$(uname -m)}"
build="${VITAEMU_BUILD:-$root/build-mac-$arch}"
# Unicorn's configure script refuses a path with a space in it.
case "$build" in *[[:space:]:]*) build="$HOME/Library/Caches/VitaEMU/build-mac-$arch" ;; esac
mkdir -p "$build/bin"
# Unicorn's configure script asks the compiler which processor it is for, and knows nothing of CMake's choice.
for tool in cc c++; do
    printf '#!/bin/sh\nexec /usr/bin/%s -arch %s "$@"\n' "$tool" "$arch" > "$build/bin/$tool"
    chmod +x "$build/bin/$tool"
done
# Without this, Unicorn builds itself for both processors at once.
export ARCHFLAGS="-arch $arch"
# Its configure script stops without a pkg-config, though it needs no package.
export PKG_CONFIG=/usr/bin/false
# VITAEMU_PROFILE: for mac-fast-build.sh
[ -f "$build/build.ninja" ] && [ -z "${VITAEMU_PROFILE:-}" ] || cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_FLAGS=-flto=thin -DCMAKE_CXX_FLAGS=-flto=thin \
    -DCMAKE_OSX_ARCHITECTURES="$arch" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DVITAEMU_PROFILE="${VITAEMU_PROFILE:-}" -DCMAKE_C_COMPILER="$build/bin/cc" -DCMAKE_CXX_COMPILER="$build/bin/c++"
if [ $# -gt 0 ]; then
    cmake --build "$build" --target "$@"
else
    cmake --build "$build"
fi
echo "built in $build"
