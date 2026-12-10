//! E1 candidate C (Zig core + platform shim). On Linux the "shim" is the
//! WebKitGTK C API declared directly with `extern`, which avoids depending on
//! @cImport/translate-c, whose APIs change between Zig releases.
//! Same behavior as the C and Rust prototypes. Not production code.
const std = @import("std");

const html = @embedFile("index.html");

const Ptr = ?*anyopaque;
const Timespec = extern struct { sec: c_long, nsec: c_long };
const CLOCK_MONOTONIC: c_int = 1;
const GTK_WINDOW_TOPLEVEL: c_int = 0;

extern fn gtk_init(argc: ?*c_int, argv: Ptr) void;
extern fn gtk_main() void;
extern fn gtk_main_quit() void;
extern fn gtk_window_new(kind: c_int) Ptr;
extern fn gtk_window_set_default_size(w: Ptr, width: c_int, height: c_int) void;
extern fn gtk_container_add(c: Ptr, w: Ptr) void;
extern fn gtk_widget_show_all(w: Ptr) void;
extern fn g_signal_connect_data(inst: Ptr, sig: [*:0]const u8, cb: *const anyopaque, data: Ptr, destroy: Ptr, flags: c_int) c_ulong;
extern fn g_object_unref(o: Ptr) void;
extern fn g_free(p: Ptr) void;
extern fn g_memory_input_stream_new_from_data(data: [*]const u8, len: isize, destroy: Ptr) Ptr;
extern fn webkit_web_context_get_default() Ptr;
extern fn webkit_web_context_register_uri_scheme(ctx: Ptr, scheme: [*:0]const u8, cb: *const anyopaque, data: Ptr, destroy: Ptr) void;
extern fn webkit_uri_scheme_request_finish(req: Ptr, stream: Ptr, len: i64, mime: [*:0]const u8) void;
extern fn webkit_user_content_manager_new() Ptr;
extern fn webkit_user_content_manager_register_script_message_handler_with_reply(m: Ptr, name: [*:0]const u8, world: ?[*:0]const u8) c_int;
extern fn webkit_web_view_new_with_user_content_manager(m: Ptr) Ptr;
extern fn webkit_web_view_load_uri(wv: Ptr, uri: [*:0]const u8) void;
extern fn webkit_script_message_reply_return_value(reply: Ptr, v: Ptr) void;
extern fn jsc_value_to_string(v: Ptr) ?[*:0]u8;
extern fn jsc_value_get_context(v: Ptr) Ptr;
extern fn jsc_value_new_string(ctx: Ptr, s: [*:0]const u8) Ptr;
extern fn clock_gettime(clk: c_int, ts: *Timespec) c_int;
extern fn getenv(name: [*:0]const u8) ?[*:0]const u8;
extern fn printf(fmt: [*:0]const u8, ...) c_int;
extern fn snprintf(buf: [*]u8, n: usize, fmt: [*:0]const u8, ...) c_int;
extern fn fflush(stream: Ptr) c_int;
extern fn strcmp(a: [*:0]const u8, b: [*:0]const u8) c_int;
extern fn strncmp(a: [*:0]const u8, b: [*:0]const u8, n: usize) c_int;

var ram_mode = false;

fn printTs(tag: [*:0]const u8) void {
    var t: Timespec = undefined;
    _ = clock_gettime(CLOCK_MONOTONIC, &t);
    const ns: i64 = @as(i64, t.sec) * 1_000_000_000 + @as(i64, t.nsec);
    _ = printf("%s %lld\n", tag, @as(c_longlong, ns));
    _ = fflush(null);
}

fn onScheme(req: Ptr, data: Ptr) callconv(.c) void {
    _ = data;
    const s = g_memory_input_stream_new_from_data(html.ptr, @intCast(html.len), null);
    webkit_uri_scheme_request_finish(req, s, @intCast(html.len), "text/html");
    g_object_unref(s);
}

fn onMsg(m: Ptr, v: Ptr, reply: Ptr, data: Ptr) callconv(.c) c_int {
    _ = m;
    _ = data;
    const s = jsc_value_to_string(v) orelse return 0;
    var quit = false;
    if (strcmp(s, "ready") == 0) {
        printTs("READY");
    } else if (strncmp(s, "result:", 7) == 0) {
        _ = printf("RESULT %s\n", s + 7);
        _ = fflush(null);
    } else if (strcmp(s, "done") == 0) {
        quit = !ram_mode;
    }
    const r = jsc_value_new_string(jsc_value_get_context(v), "ok");
    webkit_script_message_reply_return_value(reply, r);
    g_object_unref(r);
    g_free(s);
    if (quit) gtk_main_quit();
    return 1;
}

fn onDestroy(w: Ptr, data: Ptr) callconv(.c) void {
    _ = w;
    _ = data;
    gtk_main_quit();
}

pub export fn main(argc: c_int, argv: Ptr) c_int {
    _ = argc;
    _ = argv;
    gtk_init(null, null);
    const mode: [*:0]const u8 = getenv("TUREEN_BENCH") orelse "startup";
    ram_mode = strcmp(mode, "ram") == 0;

    webkit_web_context_register_uri_scheme(webkit_web_context_get_default(), "tureen", @ptrCast(&onScheme), null, null);
    const ucm = webkit_user_content_manager_new();
    _ = g_signal_connect_data(ucm, "script-message-with-reply-received::tureen", @ptrCast(&onMsg), null, null, 0);
    _ = webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", null);

    const win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_default_size(win, 800, 600);
    const wv = webkit_web_view_new_with_user_content_manager(ucm);
    gtk_container_add(win, wv);
    _ = g_signal_connect_data(win, "destroy", @ptrCast(&onDestroy), null, null, 0);

    var url: [64]u8 = undefined;
    _ = snprintf(&url, url.len, "tureen://app/index.html?mode=%s", mode);
    webkit_web_view_load_uri(wv, @ptrCast(&url));
    gtk_widget_show_all(win);
    gtk_main();
    return 0;
}

comptime {
    // Keep `std` referenced so the file stays a normal Zig module.
    _ = std;
}
