#!/usr/bin/env bash
# Configure, build and test the moon-factory desktop host.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build_dir="${BUILD_DIR:-$root/build}"
build_type="${BUILD_TYPE:-Release}"
jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"
run_tests=1
clean=0

usage() {
    cat <<EOF
usage: $(basename "$0") [options]

  --debug        configure with CMAKE_BUILD_TYPE=Debug
  --release      configure with CMAKE_BUILD_TYPE=Release (default)
  --no-tests     skip ctest after building
  --clean        delete the build directory first
  -j N           parallel build jobs (default: $jobs)
  -h, --help     show this help

environment:
  BUILD_DIR      build directory (default: $root/build)
  BUILD_TYPE     default configuration (default: Release)
  JOBS           default job count
  CMAKE_GENERATOR generator (default: Ninja)
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        --debug) build_type=Debug ;;
        --release) build_type=Release ;;
        --no-tests) run_tests=0 ;;
        --clean) clean=1 ;;
        -j)
            shift
            jobs="${1:?$(usage)}"
            ;;
        -j*) jobs="${1#-j}" ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "build: unknown option '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
    shift
done

if [ ! -f "$root/external/recomp-ui/src/recomp_launcher.h" ] ||
   [ ! -f "$root/external/ndsrecomp/recompiler/CMakeLists.txt" ]; then
    echo "build: initialising submodules"
    git -C "$root" submodule update --init --recursive
fi

if [ "$clean" = 1 ]; then
    rm -rf "$build_dir"
fi

generator="${CMAKE_GENERATOR:-Ninja}"
echo "build: $build_type in $build_dir ($generator, $jobs jobs)"
cmake -S "$root" -B "$build_dir" -G "$generator" \
    -DCMAKE_BUILD_TYPE="$build_type"
cmake --build "$build_dir" --parallel "$jobs"

if [ "$run_tests" = 1 ]; then
    ctest --test-dir "$build_dir" --output-on-failure
fi

echo "build: executable at $build_dir/moon-factory"
