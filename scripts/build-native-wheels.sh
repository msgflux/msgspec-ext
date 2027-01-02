#!/usr/bin/env bash
# Build and repair native Linux wheels from the source archive.
set -euo pipefail
cd "$(dirname "$0")/.."
dist="${1:-dist}"
sdist=$(find "$dist" -maxdepth 1 -name 'msgspec_ext-*.tar.gz' -print -quit)
if [[ -z "$sdist" ]]; then
    echo "missing source archive in $dist" >&2
    exit 1
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
unset MSGSPEC_EXT_PURE MSGSPEC_EXT_NATIVE
for version in 3.11 3.12 3.13 3.14 3.14t; do
    out="$work/$version"
    uv venv --python "$version" "$out/env"
    uv build --python "$out/env/bin/python" --wheel "$sdist" --out-dir "$out"
    wheel=$(find "$out" -maxdepth 1 -name '*.whl' -print -quit)
    if [[ -z "$wheel" || "$(basename "$wheel")" == *-py3-none-any.whl ]]; then
        echo "native wheel was not produced for Python $version" >&2
        exit 1
    fi
    uvx --with patchelf auditwheel@6.8.2 repair "$wheel" -w "$out/repaired"
    cp "$out"/repaired/*.whl "$dist/"
done
