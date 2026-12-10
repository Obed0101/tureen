//! dialog module (std tier): native file chooser and message dialog.
//! Modal, so the functional test only pings it. Throwaway code.
const api = @import("api.zig");
var A: *const api.Api = undefined;

extern fn gtk_file_chooser_native_new(title: [*:0]const u8, parent: ?*anyopaque, action: c_int, accept: [*:0]const u8, cancel: [*:0]const u8) ?*anyopaque;
extern fn gtk_native_dialog_run(d: ?*anyopaque) c_int;
extern fn gtk_file_chooser_get_filename(d: ?*anyopaque) ?[*:0]u8;
extern fn gtk_message_dialog_new(parent: ?*anyopaque, flags: c_int, kind: c_int, buttons: c_int, fmt: [*:0]const u8, ...) ?*anyopaque;
extern fn gtk_dialog_run(d: ?*anyopaque) c_int;
extern fn gtk_widget_destroy(w: ?*anyopaque) void;
extern fn g_object_unref(o: ?*anyopaque) void;

const GTK_RESPONSE_ACCEPT: c_int = -3;
const GTK_RESPONSE_OK: c_int = -5;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "dialog");
}

fn chooser(arg: [*]const u8, len: usize, r: *api.Reply, action: c_int, accept: [*:0]const u8) void {
    const title = api.g_strndup(arg, len);
    defer api.g_free(title);
    const d = gtk_file_chooser_native_new(title, A.main_window(), action, accept, "_Cancel");
    defer g_object_unref(d);
    if (gtk_native_dialog_run(d) != GTK_RESPONSE_ACCEPT) return api.replyZ(A, r, true, "");
    const f = gtk_file_chooser_get_filename(d) orelse return api.replyZ(A, r, true, "");
    api.replyZ(A, r, true, f);
    api.g_free(f);
}

fn open(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    chooser(arg, len, r, 0, "_Open");
}

fn save(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    chooser(arg, len, r, 1, "_Save");
}

fn message(arg: [*]const u8, len: usize, r: *api.Reply, kind: c_int, buttons: c_int) void {
    const text = api.g_strndup(arg, len);
    defer api.g_free(text);
    const d = gtk_message_dialog_new(A.main_window(), 1, kind, buttons, "%s", text);
    const res = gtk_dialog_run(d);
    gtk_widget_destroy(d);
    api.replyZ(A, r, true, if (res == GTK_RESPONSE_OK) "ok" else "cancel");
}

fn info(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    message(arg, len, r, 0, 1); // GTK_MESSAGE_INFO, GTK_BUTTONS_OK
}

fn confirm(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    message(arg, len, r, 2, 5); // GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("dialog.ping", &ping);
    a.register_op("dialog.open", &open);
    a.register_op("dialog.save", &save);
    a.register_op("dialog.message", &info);
    a.register_op("dialog.confirm", &confirm);
}

export const tureen_module_dialog: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "dialog", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_dialog\n.popsection");
}
