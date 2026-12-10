// sql module (opt tier): SQLite. Links the SQLite amalgamation from the same
// libsqlite3-sys crate that the Rust build uses. Mirrors ../zig/mod_sql.zig.
#include <sqlite3.h>

#include "api.h"

namespace {
const tureen_api *A;
sqlite3 *db = nullptr;

void ping(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, "sql"); }
void version(const uint8_t *, size_t, tureen_reply *r) { tureen::reply(A, r, true, sqlite3_libversion()); }

// Runs one statement; replies with the first column of the first row ("" if none).
void exec(const uint8_t *arg, size_t len, tureen_reply *r) {
  if (!db && sqlite3_open(":memory:", &db) != SQLITE_OK) return tureen::reply(A, r, false, "open_failed");
  if (len > (1u << 20)) return tureen::reply(A, r, false, "too_large");
  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db, reinterpret_cast<const char *>(arg), static_cast<int>(len), &stmt, nullptr) != SQLITE_OK)
    return tureen::reply(A, r, false, sqlite3_errmsg(db));
  int rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW && sqlite3_column_count(stmt) > 0) {
    const unsigned char *t = sqlite3_column_text(stmt, 0);
    tureen::reply(A, r, true, t ? reinterpret_cast<const char *>(t) : "");
  } else if (rc != SQLITE_DONE) {
    tureen::reply(A, r, false, sqlite3_errmsg(db));
  } else {
    tureen::reply(A, r, true, "");
  }
  sqlite3_finalize(stmt);
}

void init(const tureen_api *a) {
  A = a;
  a->register_op("sql.ping", &ping);
  a->register_op("sql.version", &version);
  a->register_op("sql.exec", &exec);
}
}  // namespace

TUREEN_MODULE(sql)
