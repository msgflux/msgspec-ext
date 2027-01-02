#!/usr/bin/env bash
# Build and verify native wheels for all supported Linux CPython versions.
set -euo pipefail
cd "$(dirname "$0")/.."
dist="${1:-dist}"
bash scripts/build-native-wheels.sh "$dist"
for version in 3.11 3.12 3.13 3.14 3.14t; do
    bash scripts/test-native-wheel.sh "$version" "$dist"
done
