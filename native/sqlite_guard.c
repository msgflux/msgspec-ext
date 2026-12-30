#include <sqlite3ext.h>
#include "msgpack_frame.h"
#include <stdatomic.h>

// Connections can load this library concurrently. Publish the dispatch table
// once and decline a second SQLite runtime with a different API table.
static _Atomic(const sqlite3_api_routines *) sqlite3_api;

// Inspect the borrowed bytes synchronously. No SQLite pointer escapes.
static void guard(sqlite3_context *ctx, int argc, sqlite3_value **args) {
  if (sqlite3_value_type(args[0]) != SQLITE_BLOB ||
      sqlite3_value_type(args[1]) != SQLITE_INTEGER) {
    sqlite3_result_int(ctx, 0);
    return;
  }
  sqlite3_int64 tag = sqlite3_value_int64(args[1]);
  const unsigned char *data = sqlite3_value_blob(args[0]);
  int n = sqlite3_value_bytes(args[0]);
  FrameReader reader = {data, (size_t)n};
  sqlite3_result_int(ctx, data && tag >= 0 && tag <= 127 &&
                              frame_valid(reader, (int)tag));
}

int sqlite3_extension_init(sqlite3 *db, char **error,
                           const sqlite3_api_routines *api) {
  const sqlite3_api_routines *expected = NULL;
  if (!atomic_compare_exchange_strong(&sqlite3_api, &expected, api) &&
      expected != api)
    return SQLITE_ERROR;
  if (sqlite3_libversion_number() < 3031000)
    return SQLITE_ERROR;
  return sqlite3_create_function(db, "msgspec_map", 2,
      SQLITE_UTF8 | SQLITE_DIRECTONLY | SQLITE_DETERMINISTIC,
      NULL, guard, NULL, NULL);
}
