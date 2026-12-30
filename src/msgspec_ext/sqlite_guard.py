"""Optional direct-only SQLite guard for compact MessagePack frames."""

import sqlite3
from pathlib import Path

_LIBRARY = Path(__file__).with_name("msgspec_guard.so")


def install(connection: sqlite3.Connection) -> bool:
    """Register msgspec_map(blob, tag) on a private connection before use."""
    config = getattr(sqlite3, "SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION", None)
    if (
        config is None
        or not hasattr(connection, "load_extension")
        or not _LIBRARY.is_file()
    ):
        return False
    try:
        enabled = connection.getconfig(config)
        connection.setconfig(config, True)
    except (AttributeError, sqlite3.Error):
        return False
    try:
        connection.load_extension(str(_LIBRARY))
    except (sqlite3.Error, OSError, RuntimeError):
        return False
    finally:
        connection.setconfig(config, enabled)
    return True
