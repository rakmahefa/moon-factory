#!/usr/bin/env bash
# Start the moon-factory host. Builds it first when the binary is missing.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
binary="${MOON_BINARY:-$root/build/moon-factory}"

if [ ! -x "$binary" ]; then
    "$root/scripts/build.sh"
fi

exec "$binary" --repo "$root" "$@"
