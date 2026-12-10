//! menu module (std tier): a menu bar on the main window. Throwaway code.
const api = @import("api.zig");
var A: *const api.Api = undefined;
var bar: ?*anyopaque = null;

extern fn gtk_menu_bar_new() ?*anyopaque;
extern fn gtk_menu_item_new_with_label(label: [*:0]const u8) ?*anyopaque;
extern fn gtk_menu_shell_append(shell: ?*anyopaque, child: ?*anyopaque) void;
extern fn gtk_box_pack_start(b: ?*anyopaque, child: ?*anyopaque, expand: c_int, fill: c_int, padding: c_uint) void;
extern fn gtk_box_reorder_child(b: ?*anyopaque, child: ?*anyopaque, pos: c_int) void;
extern fn gtk_widget_show_all(w: ?*anyopaque) void;
extern fn gtk_widget_destroy(w: ?*anyopaque) void;
extern fn g_signal_connect_data(inst: ?*anyopaque, sig: [*:0]const u8, cb: *const anyopaque, data: ?*anyopaque, destroy: ?*anyopaque, flags: c_int) c_ulong;
extern fn gtk_menu_item_get_label(item: ?*anyopaque) [*:0]const u8;
extern fn printf(fmt: [*:0]const u8, ...) c_int;

fn ping(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(A, r, true, "menu");
}

fn onActivate(item: ?*anyopaque, data: ?*anyopaque) callconv(.c) void {
    _ = data;
    _ = printf("MENU %s\n", gtk_menu_item_get_label(item));
}

// arg: labels separated by "\n"; replaces the menu bar.
fn set(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    const box = A.main_box() orelse return api.replyZ(A, r, false, "no_window");
    if (bar) |b| gtk_widget_destroy(b);
    bar = gtk_menu_bar_new();
    var count: c_int = 0;
    var start: usize = 0;
    while (start <= len) {
        var end = start;
        while (end < len and arg[end] != '\n') end += 1;
        if (end > start) {
            const label = api.g_strndup(arg + start, end - start);
            const item = gtk_menu_item_new_with_label(label);
            api.g_free(label);
            _ = g_signal_connect_data(item, "activate", @ptrCast(&onActivate), null, null, 0);
            gtk_menu_shell_append(bar, item);
            count += 1;
        }
        start = end + 1;
    }
    gtk_box_pack_start(box, bar, 0, 0, 0);
    gtk_box_reorder_child(box, bar, 0);
    gtk_widget_show_all(bar);
    var buf: [16]u8 = undefined;
    _ = api.snprintf(&buf, buf.len, "%d", count);
    api.replyZ(A, r, true, @ptrCast(&buf));
}

fn init(a: *const api.Api) callconv(.c) void {
    A = a;
    a.register_op("menu.ping", &ping);
    a.register_op("menu.set", &set);
}

export const tureen_module_menu: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "menu", .init = &init };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_menu\n.popsection");
}
