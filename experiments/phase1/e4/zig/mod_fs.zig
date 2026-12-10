//! fs module (std tier): GLib file helpers. Throwaway experiment code.
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn g_file_get_contents(path: [*:0]const u8, out: *?[*]u8, len: *usize, err: *?*api.GError) c_int;
extern fn g_file_set_contents(path: [*:0]const u8, data: [*]const u8, len: isize, err: *?*api.GError) c_int;
extern fn g_file_new_for_path(path: [*:0]const u8) ?*anyopaque;
extern fn g_file_query_info(f: ?*anyopaque, attrs: [*:0]const u8, flags: c_int, c: ?*anyopaque, err: *?*api.GError) ?*anyopaque;
extern fn g_file_info_get_size(i: ?*anyopaque) i64;
extern fn g_object_unref(o: ?*anyopaque) void;
extern fn g_dir_open(path: [*:0]const u8, flags: c_uint, err: *?*api.GError) ?*anyopaque;
extern fn g_dir_read_name(d: ?*anyopaque) ?[*:0]const u8;
extern fn g_dir_close(d: ?*anyopaque) void;
extern fn g_string_new(init: ?[*:0]const u8) *GString;
extern fn g_string_append(s: *GString, v: [*:0]const u8) *GString;
extern fn g_string_append_c(s: *GString, c: u8) *GString;
extern fn g_string_free(s: *GString, free_segment: c_int) ?[*]u8;
extern fn g_remove(path: [*:0]const u8) c_int;
extern fn g_rename(a: [*:0]const u8, b: [*:0]const u8) c_int;
extern fn g_mkdir_with_parents(path: [*:0]const u8, mode: c_int) c_int;
const GString = extern struct { str: [*]u8, len: usize, allocated_len: usize };

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "fs");
}

fn readTextFile(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    var data: ?[*]u8 = null;
    var n: usize = 0;
    var err: ?*api.GError = null;
    if (g_file_get_contents(path, &data, &n, &err) == 0) return api.replyErr(A, r, err);
    A.reply(r, 1, data.?, n);
    api.g_free(data);
}

fn writeTextFile(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const p = api.split2(arg, len) orelse return api.replyZ(A, r, false, "invalid_args");
    defer api.g_free(p[0]);
    defer api.g_free(p[1]);
    var err: ?*api.GError = null;
    if (g_file_set_contents(p[0], p[1], @intCast(api.strlen(p[1])), &err) == 0) return api.replyErr(A, r, err);
    api.replyZ(A, r, true, "");
}

fn stat(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    const f = g_file_new_for_path(path);
    defer g_object_unref(f);
    var err: ?*api.GError = null;
    const info = g_file_query_info(f, "standard::size", 0, null, &err) orelse return api.replyErr(A, r, err);
    defer g_object_unref(info);
    var buf: [32]u8 = undefined;
    _ = api.snprintf(&buf, buf.len, "%lld", @as(c_longlong, g_file_info_get_size(info)));
    api.replyZ(A, r, true, @ptrCast(&buf));
}

fn readDir(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    var err: ?*api.GError = null;
    const d = g_dir_open(path, 0, &err) orelse return api.replyErr(A, r, err);
    defer g_dir_close(d);
    const s = g_string_new(null);
    var first = true;
    while (g_dir_read_name(d)) |name| {
        if (!first) _ = g_string_append_c(s, '\n');
        first = false;
        _ = g_string_append(s, name);
    }
    A.reply(r, 1, s.str, s.len);
    _ = g_string_free(s, 1);
}

fn remove(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    api.replyZ(A, r, g_remove(path) == 0, "");
}

fn rename(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const p = api.split2(arg, len) orelse return api.replyZ(A, r, false, "invalid_args");
    defer api.g_free(p[0]);
    defer api.g_free(p[1]);
    api.replyZ(A, r, g_rename(p[0], p[1]) == 0, "");
}

fn mkdir(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    api.replyZ(A, r, g_mkdir_with_parents(path, 0o755) == 0, "");
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("fs.ping", &ping);
    a.register_op("fs.readTextFile", &readTextFile);
    a.register_op("fs.writeTextFile", &writeTextFile);
    a.register_op("fs.stat", &stat);
    a.register_op("fs.readDir", &readDir);
    a.register_op("fs.remove", &remove);
    a.register_op("fs.rename", &rename);
    a.register_op("fs.mkdir", &mkdir);
}

export const tureen_module_fs: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "fs", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_fs\n.popsection");
}
