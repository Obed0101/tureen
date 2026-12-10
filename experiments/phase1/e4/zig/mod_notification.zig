//! notification module (std tier): freedesktop Notify over D-Bus with GIO.
//! Not exercised by the functional test (no session bus on the builder).
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn g_bus_get_sync(kind: c_int, c: ?*anyopaque, err: *?*api.GError) ?*anyopaque;
extern fn g_variant_new(fmt: [*:0]const u8, ...) ?*anyopaque;
extern fn g_variant_new_array(child_type: ?*const anyopaque, children: ?*anyopaque, n: usize) ?*anyopaque;
extern fn g_variant_get(v: ?*anyopaque, fmt: [*:0]const u8, ...) void;
extern fn g_variant_unref(v: ?*anyopaque) void;
extern fn g_dbus_connection_call_sync(c: ?*anyopaque, name: [*:0]const u8, path: [*:0]const u8, iface: [*:0]const u8, method: [*:0]const u8, params: ?*anyopaque, reply_type: ?*const anyopaque, flags: c_int, timeout: c_int, cancel: ?*anyopaque, err: *?*api.GError) ?*anyopaque;
extern fn g_object_unref(o: ?*anyopaque) void;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "notification");
}

// arg: "title\nbody"
fn show(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const p = api.split2(arg, len) orelse return api.replyZ(A, r, false, "invalid_args");
    defer api.g_free(p[0]);
    defer api.g_free(p[1]);
    var err: ?*api.GError = null;
    const bus = g_bus_get_sync(2, null, &err) orelse return api.replyErr(A, r, err); // G_BUS_TYPE_SESSION
    defer g_object_unref(bus);
    var no_actions = [_:null]?[*:0]const u8{};
    const hints = g_variant_new_array("{sv}", null, 0);
    const params = g_variant_new("(susss^as@a{sv}i)", @as([*:0]const u8, "tureen-e4"), @as(c_uint, 0), @as([*:0]const u8, ""), p[0], p[1], @as([*]?[*:0]const u8, &no_actions), hints, @as(c_int, -1));
    const res = g_dbus_connection_call_sync(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify", params, "(u)", 0, 5000, null, &err) orelse return api.replyErr(A, r, err);
    var id: u32 = 0;
    g_variant_get(res, "(u)", &id);
    g_variant_unref(res);
    var buf: [16]u8 = undefined;
    _ = api.snprintf(&buf, buf.len, "%u", @as(c_uint, id));
    api.replyZ(A, r, true, @ptrCast(&buf));
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("notification.ping", &ping);
    a.register_op("notification.show", &show);
}

export const tureen_module_notification: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "notification", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_notification\n.popsection");
}
