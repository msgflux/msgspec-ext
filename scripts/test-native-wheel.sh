#!/usr/bin/env bash
# Install a built native wheel into a clean environment and test that artifact.
set -euo pipefail
if [[ $# -lt 1 ]]; then
    echo "usage: $0 <python-version> [dist-dir]" >&2
    exit 2
fi
version="$1"
dist="${2:-dist}"
root=$(cd "$(dirname "$0")/.." && pwd)
dist=$(cd "$dist" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
uv venv --python "$version" "$work/env"
python="$work/env/bin/python"
shopt -s nullglob
case "$version" in
    3.11) wheels=("$dist"/*-cp311-cp311-*.whl) ;;
    3.12) wheels=("$dist"/*-cp312-cp312-*.whl) ;;
    3.13) wheels=("$dist"/*-cp313-cp313-*.whl) ;;
    3.14) wheels=("$dist"/*-cp314-cp314-*.whl) ;;
    3.14t) wheels=("$dist"/*-cp314-cp314t-*.whl) ;;
    *) echo "unsupported Python version: $version" >&2; exit 2 ;;
esac
if [[ ${#wheels[@]} -ne 1 ]]; then
    echo "expected one native wheel for Python $version, found ${#wheels[@]}" >&2
    exit 1
fi
uv pip install --python "$python" "${wheels[0]}" pytest
cp "$root/tests/test_json_guard.py" "$root/tests/test_sqlite_guard.py" "$work/"
if [[ "$version" == "3.14t" ]]; then
    cp "$root/tests/test_free_threading.py" "$work/"
fi
cd "$work"
"$python" - <<'PY'
import pathlib
import sys

import msgspec_ext.json_guard as guard
from msgspec_ext.json_guard import json_size_step, json_utf8_blocks

assert callable(json_size_step) and callable(json_utf8_blocks)
path = pathlib.Path(guard.__file__).resolve()
assert not path.name.endswith(".py"), path
assert path.is_relative_to(pathlib.Path(sys.prefix).resolve()), path
print(f"native guard loaded from {path}")
PY
"$python" -m pytest -q -c /dev/null test_json_guard.py test_sqlite_guard.py
if [[ "$version" == "3.14t" ]]; then
    "$python" - <<'PY'
import sys

assert not sys._is_gil_enabled()
from msgspec_ext.json_guard import json_size_step, json_utf8_blocks  # noqa: F401

assert not sys._is_gil_enabled()
print("GIL remains disabled after native import")
PY
    PYTHONMALLOC=debug "$python" -m pytest -q -c /dev/null test_free_threading.py
fi
