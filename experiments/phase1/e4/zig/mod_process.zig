//! process module (opt tier): run a command line and capture stdout.
//! A real module would enforce an allowlist; omitted in this experiment.
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn g_spawn_command_line_sync(cmd: [*:0]const u8, out: *?[*:0]u8, err_out: *?[*:0]u8, status: *c_int, err: *?*api.GError) c_int;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "process");
}

fn run(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const cmd = api.g_strndup(arg, len);
    defer api.g_free(cmd);
    var out: ?[*:0]u8 = null;
    var errout: ?[*:0]u8 = null;
    var status: c_int = 0;
    var err: ?*api.GError = null;
    if (g_spawn_command_line_sync(cmd, &out, &errout, &status, &err) == 0) return api.replyErr(A, r, err);
    defer api.g_free(out);
    defer api.g_free(errout);
    api.replyZ(A, r, status == 0, out orelse "");
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("process.ping", &ping);
    a.register_op("process.run", &run);
}

export const tureen_module_process: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "process", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_process\n.popsection");
}
