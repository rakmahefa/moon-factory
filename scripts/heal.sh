#!/usr/bin/env bash
# Heal recorded first hits. Report-only unless --apply is passed.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
python="${PYTHON:-python3}"

exec "$python" "$root/tools/heal.py" --repo "$root" "$@"
