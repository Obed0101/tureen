//! sql module (opt tier): SQLite. Links the same libsqlite3.a that the Rust
//! build compiles (rusqlite, bundled), so both candidates carry identical
//! SQLite code. Throwaway code.
const api = @import("api.zig");
var A: *const api.Api = undefined;
var db: ?*anyopaque = null;

extern fn sqlite3_open(path: [*:0]const u8, db: *?*anyopaque) c_int;
extern fn sqlite3_prepare_v2(db: ?*anyopaque, sql: [*]const u8, n: c_int, stmt: *?*anyopaque, tail: ?*?[*]const u8) c_int;
extern fn sqlite3_step(stmt: ?*anyopaque) c_int;
extern fn sqlite3_column_text(stmt: ?*anyopaque, col: c_int) ?[*:0]const u8;
extern fn sqlite3_column_count(stmt: ?*anyopaque) c_int;
extern fn sqlite3_finalize(stmt: ?*anyopaque) c_int;
extern fn sqlite3_errmsg(db: ?*anyopaque) [*:0]const u8;
extern fn sqlite3_libversion() [*:0]const u8;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "sql");
}

fn version(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, sqlite3_libversion());
}

// Runs one statement; replies with the first column of the first row ("" if none).
fn exec(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    if (db == null and sqlite3_open(":memory:", &db) != 0) return api.replyZ(A, r, false, "open_failed");
    if (len > 1 << 20) return api.replyZ(A, r, false, "too_large");
    var stmt: ?*anyopaque = null;
    if (sqlite3_prepare_v2(db, arg, @intCast(len), &stmt, null) != 0) return api.replyZ(A, r, false, sqlite3_errmsg(db));
    defer _ = sqlite3_finalize(stmt);
    const rc = sqlite3_step(stmt);
    if (rc == 100 and sqlite3_column_count(stmt) > 0) { // SQLITE_ROW
        return api.replyZ(A, r, true, sqlite3_column_text(stmt, 0) orelse "");
    }
    if (rc != 101) return api.replyZ(A, r, false, sqlite3_errmsg(db)); // SQLITE_DONE
    api.replyZ(A, r, true, "");
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("sql.ping", &ping);
    a.register_op("sql.version", &version);
    a.register_op("sql.exec", &exec);
}

export const tureen_module_sql: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "sql", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_sql\n.popsection");
}
