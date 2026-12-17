#!/usr/bin/env bash
# Compile every configured RF3 module bank (no heal records are read).
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
python="${PYTHON:-python3}"

exec "$python" "$root/tools/build_banks.py" --repo "$root" "$@"
