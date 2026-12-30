import sysconfig
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier

import pytest

guard = pytest.importorskip("msgspec_ext.json_guard")
pytestmark = pytest.mark.skipif(
    not sysconfig.get_config_var("Py_GIL_DISABLED"), reason="requires free-threaded ABI"
)


def parallel(operation):
    barrier = Barrier(4)

    def run(index):
        barrier.wait(timeout=10)
        return operation(index)

    with ThreadPoolExecutor(max_workers=4) as pool:
        return list(pool.map(run, range(4)))


def test_shared_iterator_consumes_each_block_once():
    parts = tuple(i.to_bytes(8) for i in range(10000))
    blocks = guard.json_utf8_blocks(parts, 8)
    groups = parallel(lambda _: list(blocks))
    assert sorted(block for group in groups for block in group) == list(parts)


def test_concurrent_cache_replacement():
    cache = guard.json_size_cache()

    def size(index):
        for i in range(500):
            text = 'a"🌍\n'[index] * (11000 + i)
            row = {"type": "message", "role": "assistant", "content": text}
            guard.project_chatml([row], cache)
            args = ((text,), 0, 0, 100000)
            assert guard.json_size_step(*args, cache) == guard.json_size_step(*args)

    parallel(size)


def test_record_and_buffer_mutation():
    row = {}
    rows = [row]
    buffer = bytearray()

    def access(index):
        for i in range(3000):
            if index == 0:
                rows.clear()
                row.clear()
                row.update(type="message", role="assistant", content=str(i), id=str(i))
                rows.append(row)
                buffer[:] = b'{"id":"test","value":42}'
            else:
                guard.copy_plain_tree(rows)
                guard.same_plain_tree(rows, rows)
                guard.project_chatml(rows)
                guard.chatml_json_parts(rows, 512)
                guard.distinct_strings(rows, "id")
                guard.capture_indexed_maps(
                    [(0, b"\x92\x01\x80")], [row], 1, bool, "id", 4096, 96
                )
                guard.omit_string(buffer, b'"id"')

    parallel(access)


def test_concurrent_sqlite_load():
    import sqlite3

    from msgspec_ext import sqlite_guard

    if not hasattr(sqlite3.Connection, "load_extension"):
        pytest.skip("extension loading unavailable")

    def load(_):
        for _ in range(50):
            db = sqlite3.connect(":memory:")
            try:
                assert sqlite_guard.install(db)
                assert db.execute("SELECT msgspec_map(x'920180', 1)").fetchone() == (1,)
            finally:
                db.close()

    parallel(load)
