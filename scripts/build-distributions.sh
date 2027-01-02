#!/usr/bin/env bash
# Build the source archive, universal fallback wheel, and native Linux wheels.
set -euo pipefail
cd "$(dirname "$0")/.."
dist="${1:-dist}"
rm -rf "$dist"
mkdir -p "$dist"

uv build --sdist --out-dir "$dist"
sdist=$(find "$dist" -maxdepth 1 -name 'msgspec_ext-*.tar.gz' -print -quit)
if [[ -z "$sdist" ]]; then
    echo "missing source archive in $dist" >&2
    exit 1
fi

# macOS, Windows, and Linux ARM64 are explicit pure-Python packaging targets
# until native wheels are built and tested for them.
MSGSPEC_EXT_PURE=1 uv build --wheel "$sdist" --out-dir "$dist"

bash scripts/build-native-wheels.sh "$dist"
