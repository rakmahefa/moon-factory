#!/usr/bin/env bash
# Build ndsrecomp's runner for RF3 with the generated banks in
# generated/banks/rf3. Uses FreeBIOS + generated firmware (no retail
# BIOS/firmware dumps needed); run the runner with
#   --freebios --generated-firmware --boot direct.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_dir="$root/external/ndsrecomp/runner"
build_dir="${NDS_RUNNER_BUILD_DIR:-$root/build/runner}"
gen_dir="${NDS_GENERATED_DIR:-$root/build/nds-gen}"
bank_dir="$root/generated/banks/rf3"
ui_dir="${NDS_RECOMP_UI_ROOT:-$root/external/recomp-ui}"
jobs="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}"
rom_sha1="$(python3 - "$root/config/rf3/manifest.json" <<'PY'
import json, sys
print(json.load(open(sys.argv[1]))["rom"]["sha1"])
PY
)"

if [ ! -f "$source_dir/CMakeLists.txt" ]; then
    echo "runner: initialising ndsrecomp submodule" >&2
    git -C "$root" submodule update --init --recursive external/ndsrecomp
fi
if [ ! -f "$bank_dir/rf3_arm9_00_dispatch.c" ]; then
    echo "runner: banks missing; run scripts/build-banks.sh first" >&2
    exit 1
fi

# The runner links the retail BIOS banks unconditionally. RF3 runs on
# FreeBIOS, so supply empty dispatch tables instead of ROM-derived dumps.
mkdir -p "$gen_dir"
cp -f "$root/external/ndsrecomp/generated/freebios_arm"* "$gen_dir/"
for cpu in arm9 arm7; do
    printf '/* Stub retail BIOS body; the runner is started with --freebios. */\n' \
        > "$gen_dir/${cpu}_bios.c"
    printf '#include "runtime_arm.h"\nconst NdsDispatchEntry g_dispatch_%s_bios[] = {{0xFFFFFFFFu, 0u, 0, 0}};\nconst unsigned g_dispatch_%s_bios_len = 0u;\n' \
        "$cpu" "$cpu" > "$gen_dir/${cpu}_bios_dispatch.c"
done

# ndsrecomp's runner CMake does not yet list recomp-ui's theme override
# helper; the shared runtime UI references it, so link it in.
mkdir -p "$build_dir"
cc -O2 -I"$ui_dir/src" -I"$ui_dir/src/common" -c \
    "$ui_dir/src/common/launcher_theme_overrides.c" \
    -o "$build_dir/launcher_theme_overrides.o"

cmake -G Ninja -S "$source_dir" -B "$build_dir" \
    -DNDS_BOOTSTRAP_FIRMWARE=ON \
    -DNDS_GENERATED_DIR="$gen_dir" \
    -DNDS_TITLE_BANK_DIR="$bank_dir" \
    -DNDS_TITLE_ROM_SHA1="$rom_sha1" \
    -DNDS_RECOMP_UI_ROOT="$ui_dir" \
    -DNDS_SDL_BACKEND=SDL3 \
    -DNDS_ENABLE_COMPUTE_RENDERER=OFF \
    -DCMAKE_EXE_LINKER_FLAGS="$build_dir/launcher_theme_overrides.o"
cmake --build "$build_dir" --target nds_runner --parallel "$jobs"

echo "runner: $build_dir/nds_runner"
