#!/usr/bin/env bash
# Build from the same source archive as the universal wheel.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for version in 3.11 3.12 3.13 3.14 3.14t; do
    out="$work/$version"
    uv venv --python "$version" "$out/env"
    MSGSPEC_EXT_NATIVE=1 uv build --python "$out/env/bin/python" --wheel dist/*.tar.gz --out-dir "$out"
    uvx --with patchelf auditwheel@6.8.2 repair "$out"/*.whl -w "$out/repaired"
    uv pip install --python "$out/env/bin/python" "$out"/repaired/*.whl pytest
    "$out/env/bin/python" -c 'from msgspec_ext.json_guard import eligible; assert eligible({}, 1, 0)'
    "$out/env/bin/python" -m pytest -q -c /dev/null tests/test_json_guard.py tests/test_sqlite_guard.py
    if [[ "$version" == 3.14t ]]; then
        "$out/env/bin/python" -c 'import sys; assert not sys._is_gil_enabled(); import msgspec_ext.json_guard; assert not sys._is_gil_enabled()'
        PYTHONMALLOC=debug "$out/env/bin/python" -m pytest -q -c /dev/null tests/test_free_threading.py
    fi
    cp "$out"/repaired/*.whl dist/
done
