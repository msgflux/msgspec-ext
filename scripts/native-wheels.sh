#!/usr/bin/env bash
# Build from the same source archive as the universal wheel.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for version in 3.11 3.12 3.13 3.14; do
    out="$work/$version"
    MSGSPEC_EXT_NATIVE=1 uv build --python "$version" --wheel dist/*.tar.gz --out-dir "$out"
    uvx --with patchelf auditwheel@6.8.2 repair "$out"/*.whl -w "$out/repaired"
    uv venv --python "$version" "$out/env"
    uv pip install --python "$out/env/bin/python" "$out"/repaired/*.whl pytest
    "$out/env/bin/python" -c 'from msgspec_ext.json_guard import eligible; assert eligible({}, 1, 0)'
    "$out/env/bin/python" -m pytest -q -c /dev/null tests/test_json_guard.py tests/test_sqlite_guard.py
    cp "$out"/repaired/*.whl dist/
done
