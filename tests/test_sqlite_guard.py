import sqlite3

import msgspec
import pytest

from msgspec_ext import sqlite_guard


def test_missing_library(monkeypatch, tmp_path):
    monkeypatch.setattr(sqlite_guard, "_LIBRARY", tmp_path / "absent.so")
    db = sqlite3.connect(":memory:")
    try:
        assert not sqlite_guard.install(db)
    finally:
        db.close()


def test_sqlite_frame_guard():
    guard = pytest.importorskip("msgspec_ext.json_guard")
    if not hasattr(sqlite3, "SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION") or not hasattr(
        sqlite3.Connection, "load_extension"
    ):
        pytest.skip("No connection-local extension control")
    db = sqlite3.connect(":memory:")
    try:
        flag = sqlite3.SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION
        before = db.getconfig(flag)
        assert sqlite_guard.install(db)
        assert db.getconfig(flag) == before
        frame = msgspec.msgpack.encode([1, {"payload": ["Olá", 2, True]}])
        for data in (
            frame,
            frame[:-1],
            frame + b"x",
            None,
            "x",
            b"",
            b"\x92\x01\x81\xa1x\xa1\xff",
            msgspec.msgpack.encode([1, {"n": float("inf")}]),
        ):
            for tag in (1, 2, -1, 2**40):
                (value,) = db.execute(
                    "SELECT msgspec_map(?, ?)", (data, tag)
                ).fetchone()
                assert value == guard.msgpack_map(data, tag)
        db.execute("CREATE VIEW indirect AS SELECT msgspec_map(NULL,1)")
        with pytest.raises(sqlite3.OperationalError):
            db.execute("SELECT * FROM indirect")
    finally:
        db.close()


def test_unloadable_library_restores_setting(monkeypatch, tmp_path):
    if not hasattr(sqlite3, "SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION") or not hasattr(
        sqlite3.Connection, "load_extension"
    ):
        pytest.skip("No connection-local extension control")
    invalid = tmp_path / "invalid.so"
    invalid.write_bytes(b"invalid")
    monkeypatch.setattr(sqlite_guard, "_LIBRARY", invalid)
    db = sqlite3.connect(":memory:")
    try:
        flag = sqlite3.SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION
        db.setconfig(flag, False)
        assert not sqlite_guard.install(db)
        assert not db.getconfig(flag)
    finally:
        db.close()
