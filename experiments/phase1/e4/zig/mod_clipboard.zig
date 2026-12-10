//! clipboard module (std tier): GTK clipboard, text only. Throwaway code.
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn gdk_atom_intern_static_string(name: [*:0]const u8) ?*anyopaque;
extern fn gtk_clipboard_get(atom: ?*anyopaque) ?*anyopaque;
extern fn gtk_clipboard_set_text(cb: ?*anyopaque, text: [*]const u8, len: c_int) void;
extern fn gtk_clipboard_wait_for_text(cb: ?*anyopaque) ?[*:0]u8;

fn clipboard() ?*anyopaque {
    return gtk_clipboard_get(gdk_atom_intern_static_string("CLIPBOARD"));
}

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "clipboard");
}

fn writeText(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    if (len > 1 << 20) return api.replyZ(A, r, false, "too_large");
    gtk_clipboard_set_text(clipboard(), arg, @intCast(len));
    api.replyZ(A, r, true, "");
}

fn readText(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    const t = gtk_clipboard_wait_for_text(clipboard()) orelse return api.replyZ(A, r, true, "");
    api.replyZ(A, r, true, t);
    api.g_free(t);
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("clipboard.ping", &ping);
    a.register_op("clipboard.writeText", &writeText);
    a.register_op("clipboard.readText", &readText);
}

export const tureen_module_clipboard: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "clipboard", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_clipboard\n.popsection");
}
