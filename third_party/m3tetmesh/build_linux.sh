#!/usr/bin/env bash
# ===========================================================================
#  Build libm3tetmesh.so - Mould3r's wrapper around fTetWild (3D tet meshing).
#
#  On Ubuntu 24.04 it needs:
#      sudo apt install build-essential cmake git libeigen3-dev libgmp-dev
#  Then:  bash build_linux.sh
#  and configure the program that uses it again: mould3r-core's CMakeLists.txt
#  finds the result in out/. The first run downloads fTetWild and its pinned
#  dependencies from GitHub, and takes several minutes.
#
#  Eigen (3.4.0, the version fTetWild pins) and GMP come from Ubuntu here;
#  build_windows.bat has to bring its own.
#
#  Output: out/lib/libm3tetmesh.so, out/licenses/<dependency>/
# ===========================================================================
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
arch="$(gcc -print-multiarch)"
gmp="/usr/lib/$arch/libgmp.so"
[ -e "$gmp" ] || { echo "[m3tetmesh] $gmp not found: sudo apt install libgmp-dev"; exit 1; }
gmp_h="/usr/include/$arch"
[ -e "$gmp_h/gmp.h" ] || gmp_h=/usr/include

cmake -S "$here" -B "$here/build" -DCMAKE_BUILD_TYPE=Release -DM3_USE_CALLER_EIGEN=ON \
      -DM3_USE_MINI_GMP=OFF -DGMP_INCLUDE_DIRS="$gmp_h" -DGMP_LIBRARIES="$gmp"
# One compiler for every 2 GB of memory: some of these files need that much.
jobs="$(nproc)"
fit="$(awk '/^MemTotal/ { print int($2 / 2000000) }' /proc/meminfo)"
[ "$fit" -ge 1 ] || fit=1
[ "$jobs" -le "$fit" ] || jobs="$fit"
cmake --build "$here/build" --target m3tetmesh -j "$jobs"

mkdir -p "$here/out/lib"
cp "$here/build/libm3tetmesh.so" "$here/out/lib/"
for d in "$here"/build/_deps/*-src; do
    to="$here/out/licenses/$(basename "$d")"
    mkdir -p "$to"
    for f in "$d"/LICENSE* "$d"/LICENCE* "$d"/COPYING*; do
        if [ -f "$f" ]; then cp "$f" "$to/"; fi
    done
done
echo "[m3tetmesh] Done: $here/out/lib/libm3tetmesh.so"
