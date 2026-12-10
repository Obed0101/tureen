//! E4 module ABI shared by the Zig core and modules. See ../API.md.
pub const Reply = opaque {};
pub const Handler = *const fn (arg: [*]const u8, len: usize, r: *Reply) callconv(.c) void;
pub const Api = extern struct {
    abi: u32,
    register_op: *const fn (name: [*:0]const u8, h: Handler) callconv(.c) void,
    reply: *const fn (r: *Reply, ok: c_int, data: [*]const u8, len: usize) callconv(.c) void,
    main_window: *const fn () callconv(.c) ?*anyopaque,
    main_box: *const fn () callconv(.c) ?*anyopaque,
};
pub const Module = extern struct {
    abi: u32,
    name: [*:0]const u8,
    init: *const fn (api: *const Api) callconv(.c) void,
};

pub const GError = extern struct { domain: u32, code: c_int, message: [*:0]u8 };
pub extern fn g_strndup(s: [*]const u8, n: usize) [*:0]u8;
pub extern fn g_free(p: ?*anyopaque) void;
pub extern fn g_error_free(e: *GError) void;
pub extern fn strlen(s: [*:0]const u8) usize;
pub extern fn snprintf(buf: [*]u8, n: usize, fmt: [*:0]const u8, ...) c_int;

/// Reply with a NUL-terminated string.
pub fn replyZ(a: *const Api, r: *Reply, ok: bool, s: [*:0]const u8) void {
    a.reply(r, @intFromBool(ok), s, strlen(s));
}

/// Reply with a GError message (and free it).
pub fn replyErr(a: *const Api, r: *Reply, e: ?*GError) void {
    if (e) |err| {
        replyZ(a, r, false, err.message);
        g_error_free(err);
    } else replyZ(a, r, false, "error");
}

/// Split "a\nb" into two NUL-terminated copies (free both with g_free).
pub fn split2(arg: [*]const u8, len: usize) ?[2][*:0]u8 {
    var i: usize = 0;
    while (i < len and arg[i] != '\n') : (i += 1) {}
    if (i == len) return null;
    return .{ g_strndup(arg, i), g_strndup(arg + i + 1, len - i - 1) };
}
