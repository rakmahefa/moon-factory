#!/usr/bin/env bash
# Extract ARM9/ARM7/overlay images and generate the recompiler configs.
# This is the only project step that reads the retail ROM.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
python="${PYTHON:-python3}"
rom="${ROM:-$root/rom/rf3-usa.nds}"

exec "$python" "$root/tools/rf3_extract.py" \
    --repo "$root" --rom "$rom" "$@"
