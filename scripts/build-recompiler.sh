#!/usr/bin/env bash
# Build ndsrecomp's recompiler binary, which tools/heal.py and
# tools/build_banks.py invoke to emit C banks.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="$root/external/ndsrecomp/recompiler"
build_dir="${NDSRECOMP_BUILD_DIR:-$source_dir/build}"
jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"

if [ ! -f "$source_dir/CMakeLists.txt" ]; then
    echo "recompiler: initialising ndsrecomp submodule" >&2
    git -C "$root" submodule update --init --recursive external/ndsrecomp
fi

cmake -S "$source_dir" -B "$build_dir" -G "${CMAKE_GENERATOR:-Ninja}" \
    -DCMAKE_BUILD_TYPE=Release
cmake --build "$build_dir" --parallel "$jobs"

echo "recompiler: $build_dir/nds_recompile"
