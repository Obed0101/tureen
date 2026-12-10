//! store module (opt tier): key-value store on a GKeyFile. Throwaway code.
const api = @import("api.zig");
var A: *const api.Api = undefined;
var kf: ?*anyopaque = null;

extern fn g_key_file_new() ?*anyopaque;
extern fn g_key_file_set_string(k: ?*anyopaque, group: [*:0]const u8, key: [*:0]const u8, v: [*:0]const u8) void;
extern fn g_key_file_get_string(k: ?*anyopaque, group: [*:0]const u8, key: [*:0]const u8, err: *?*api.GError) ?[*:0]u8;
extern fn g_key_file_remove_key(k: ?*anyopaque, group: [*:0]const u8, key: [*:0]const u8, err: *?*api.GError) c_int;
extern fn g_key_file_save_to_file(k: ?*anyopaque, path: [*:0]const u8, err: *?*api.GError) c_int;
extern fn g_key_file_load_from_file(k: ?*anyopaque, path: [*:0]const u8, flags: c_int, err: *?*api.GError) c_int;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "store");
}

fn set(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const p = api.split2(arg, len) orelse return api.replyZ(A, r, false, "invalid_args");
    defer api.g_free(p[0]);
    defer api.g_free(p[1]);
    g_key_file_set_string(kf, "store", p[0], p[1]);
    api.replyZ(A, r, true, "");
}

fn get(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const key = api.g_strndup(arg, len);
    defer api.g_free(key);
    var err: ?*api.GError = null;
    const v = g_key_file_get_string(kf, "store", key, &err) orelse return api.replyErr(A, r, err);
    api.replyZ(A, r, true, v);
    api.g_free(v);
}

fn delete(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const key = api.g_strndup(arg, len);
    defer api.g_free(key);
    var err: ?*api.GError = null;
    if (g_key_file_remove_key(kf, "store", key, &err) == 0) return api.replyErr(A, r, err);
    api.replyZ(A, r, true, "");
}

fn saveLoad(arg: [*]const u8, len: usize, r: *api.Reply, do_save: bool) void {
    const path = api.g_strndup(arg, len);
    defer api.g_free(path);
    var err: ?*api.GError = null;
    const ok = if (do_save) g_key_file_save_to_file(kf, path, &err) else g_key_file_load_from_file(kf, path, 0, &err);
    if (ok == 0) return api.replyErr(A, r, err);
    api.replyZ(A, r, true, "");
}

fn save(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    saveLoad(arg, len, r, true);
}

fn load(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    saveLoad(arg, len, r, false);
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    kf = g_key_file_new();
    a.register_op("store.ping", &ping);
    a.register_op("store.set", &set);
    a.register_op("store.get", &get);
    a.register_op("store.delete", &delete);
    a.register_op("store.save", &save);
    a.register_op("store.load", &load);
}

export const tureen_module_store: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "store", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_store\n.popsection");
}
