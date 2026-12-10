//! shell module (std tier): open a URI with the default handler. Not
//! exercised by the functional test (it would launch an application).
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn g_app_info_launch_default_for_uri(uri: [*:0]const u8, ctx: ?*anyopaque, err: *?*api.GError) c_int;
extern fn g_filename_to_uri(path: [*:0]const u8, host: ?[*:0]const u8, err: *?*api.GError) ?[*:0]u8;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "shell");
}

fn open(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const target = api.g_strndup(arg, len);
    defer api.g_free(target);
    var err: ?*api.GError = null;
    // Absolute paths become file:// URIs; anything else must already be a URI.
    var uri: [*:0]u8 = target;
    var owned = false;
    if (len > 0 and arg[0] == '/') {
        uri = g_filename_to_uri(target, null, &err) orelse return api.replyErr(A, r, err);
        owned = true;
    }
    defer if (owned) api.g_free(uri);
    if (g_app_info_launch_default_for_uri(uri, null, &err) == 0) return api.replyErr(A, r, err);
    api.replyZ(A, r, true, "");
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("shell.ping", &ping);
    a.register_op("shell.open", &open);
}

export const tureen_module_shell: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "shell", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_shell\n.popsection");
}
