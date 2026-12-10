//! E4 core, candidate C (Zig). Window + WebKitGTK + custom scheme + op
//! registry. Modules are found in the `tureen_mods` linker section (static)
//! or loaded with dlopen from TUREEN_MODULES. Throwaway experiment code.
const api = @import("api.zig");

const html = @embedFile("index.html");

const Ptr = ?*anyopaque;
const Timespec = extern struct { sec: c_long, nsec: c_long };

extern fn gtk_init(argc: ?*c_int, argv: Ptr) void;
extern fn gtk_main() void;
extern fn gtk_main_quit() void;
extern fn gtk_window_new(kind: c_int) Ptr;
extern fn gtk_window_set_default_size(w: Ptr, width: c_int, height: c_int) void;
extern fn gtk_box_new(orientation: c_int, spacing: c_int) Ptr;
extern fn gtk_box_pack_start(b: Ptr, child: Ptr, expand: c_int, fill: c_int, padding: c_uint) void;
extern fn gtk_container_add(c: Ptr, w: Ptr) void;
extern fn gtk_widget_show_all(w: Ptr) void;
extern fn g_signal_connect_data(inst: Ptr, sig: [*:0]const u8, cb: *const anyopaque, data: Ptr, destroy: Ptr, flags: c_int) c_ulong;
extern fn g_object_unref(o: Ptr) void;
extern fn g_malloc(n: usize) ?[*]u8;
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
extern fn fprintf(f: Ptr, fmt: [*:0]const u8, ...) c_int;
extern fn fflush(stream: Ptr) c_int;
extern fn strcmp(a: [*:0]const u8, b: [*:0]const u8) c_int;
extern fn exit(code: c_int) noreturn;
extern fn readlink(path: [*:0]const u8, buf: [*]u8, n: usize) isize;
extern fn dlopen(path: [*:0]const u8, flags: c_int) Ptr;
extern fn dlsym(h: Ptr, name: [*:0]const u8) Ptr;
extern fn dlerror() ?[*:0]const u8;
extern var stderr: Ptr;
extern const __start_tureen_mods: api.Module;
extern const __stop_tureen_mods: api.Module;

fn nowNs() i64 {
    var t: Timespec = undefined;
    _ = clock_gettime(1, &t);
    return @as(i64, t.sec) * 1_000_000_000 + @as(i64, t.nsec);
}

// ---- registry -------------------------------------------------------------

const Op = struct { name: [*:0]const u8, h: api.Handler };
var ops: [128]Op = undefined;
var n_ops: usize = 0;
var mod_names: [32][*:0]const u8 = undefined;
var n_mods: usize = 0;
var window: Ptr = null;
var vbox: Ptr = null;
var quit_after_reply = false;

const Reply = extern struct { ok: c_int, data: ?[*]u8, len: usize };

fn registerOp(name: [*:0]const u8, h: api.Handler) callconv(.c) void {
    if (n_ops == ops.len) return;
    ops[n_ops] = .{ .name = name, .h = h };
    n_ops += 1;
}

fn replyFn(r: *api.Reply, ok: c_int, data: [*]const u8, len: usize) callconv(.c) void {
    const rep: *Reply = @ptrCast(@alignCast(r));
    const buf = g_malloc(len + 2) orelse return;
    buf[0] = if (ok != 0) '1' else '0';
    @memcpy(buf[1 .. len + 1], data[0..len]);
    buf[len + 1] = 0;
    rep.* = .{ .ok = ok, .data = buf, .len = len + 1 };
}

fn mainWindow() callconv(.c) ?*anyopaque {
    return window;
}

fn mainBox() callconv(.c) ?*anyopaque {
    return vbox;
}

const the_api: api.Api = .{
    .abi = 1,
    .register_op = &registerOp,
    .reply = &replyFn,
    .main_window = &mainWindow,
    .main_box = &mainBox,
};

fn initModule(m: *const api.Module) void {
    if (m.abi != 1) return;
    m.init(&the_api);
    if (n_mods < mod_names.len) {
        mod_names[n_mods] = m.name;
        n_mods += 1;
    }
}

// ---- core ops (registered through the same ABI as modules) ----------------

fn opModules(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    var buf: [512]u8 = undefined;
    var n: usize = 0;
    for (mod_names[0..n_mods], 0..) |name, i| {
        if (i > 0 and n < buf.len) {
            buf[n] = ',';
            n += 1;
        }
        const s = name[0..api.strlen(name)];
        const k = @min(s.len, buf.len - n);
        @memcpy(buf[n .. n + k], s[0..k]);
        n += k;
    }
    replyFn(r, 1, &buf, n);
}

fn opPing(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    api.replyZ(&the_api, r, true, "core");
}

fn opReady(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    _ = printf("READY %lld\n", @as(c_longlong, nowNs()));
    _ = fflush(null);
    api.replyZ(&the_api, r, true, "");
}

fn opResult(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = printf("RESULT %.*s\n", @as(c_int, @intCast(len)), arg);
    _ = fflush(null);
    api.replyZ(&the_api, r, true, "");
}

fn opDone(arg: [*]const u8, len: usize, r: *api.Reply) callconv(.c) void {
    _ = arg;
    _ = len;
    quit_after_reply = true;
    api.replyZ(&the_api, r, true, "");
}

fn coreInit(a: *const api.Api) callconv(.c) void {
    a.register_op("core.modules", &opModules);
    a.register_op("core.ping", &opPing);
    a.register_op("core.ready", &opReady);
    a.register_op("core.result", &opResult);
    a.register_op("core.done", &opDone);
}

export const tureen_module_core: api.Module linksection("tureen_mods") = .{ .abi = 1, .name = "core", .init = &coreInit };
// lld drops sections that only __start_/__stop_ reference (start-stop-gc).
// A pointer in a retained ("R") section keeps the entry, like Rust #[used].
comptime {
    asm (".pushsection .tureen_keep,\"awR\",@progbits\n.balign 8\n.quad tureen_module_core\n.popsection");
}

// ---- WebKitGTK glue ---------------------------------------------------------

fn onScheme(req: Ptr, data: Ptr) callconv(.c) void {
    _ = data;
    const s = g_memory_input_stream_new_from_data(html.ptr, @intCast(html.len), null);
    webkit_uri_scheme_request_finish(req, s, @intCast(html.len), "text/html");
    g_object_unref(s);
}

fn dispatch(msg: [*:0]const u8, rep: *Reply) void {
    const len = api.strlen(msg);
    const m = msg[0..len];
    // id \n op \n arg ; the id is not needed with reply-capable messages.
    const nl1 = indexOf(m, 0) orelse return api.replyZ(&the_api, @ptrCast(rep), false, "bad_message");
    const nl2 = indexOf(m, nl1 + 1) orelse return api.replyZ(&the_api, @ptrCast(rep), false, "bad_message");
    const op = m[nl1 + 1 .. nl2];
    const arg = m[nl2 + 1 ..];
    for (ops[0..n_ops]) |o| {
        const name = o.name[0..api.strlen(o.name)];
        if (eql(name, op)) {
            o.h(arg.ptr, arg.len, @ptrCast(rep));
            if (rep.data == null) api.replyZ(&the_api, @ptrCast(rep), false, "no_reply");
            return;
        }
    }
    api.replyZ(&the_api, @ptrCast(rep), false, "unknown_op");
}

fn indexOf(s: []const u8, from: usize) ?usize {
    var i = from;
    while (i < s.len) : (i += 1) if (s[i] == '\n') return i;
    return null;
}

fn eql(a: []const u8, b: []const u8) bool {
    if (a.len != b.len) return false;
    for (a, b) |x, y| if (x != y) return false;
    return true;
}

fn onMsg(m: Ptr, v: Ptr, reply: Ptr, data: Ptr) callconv(.c) c_int {
    _ = m;
    _ = data;
    const s = jsc_value_to_string(v) orelse return 0;
    var rep: Reply = .{ .ok = 0, .data = null, .len = 0 };
    dispatch(s, &rep);
    api.g_free(s);
    const out: [*:0]const u8 = if (rep.data) |d| @ptrCast(d) else "0";
    const r = jsc_value_new_string(jsc_value_get_context(v), out);
    webkit_script_message_reply_return_value(reply, r);
    g_object_unref(r);
    if (rep.data) |d| api.g_free(d);
    if (quit_after_reply) gtk_main_quit();
    return 1;
}

fn onDestroy(w: Ptr, data: Ptr) callconv(.c) void {
    _ = w;
    _ = data;
    gtk_main_quit();
}

fn loadDynamic(list: [*:0]const u8) void {
    var exe: [4096]u8 = undefined;
    const n = readlink("/proc/self/exe", &exe, exe.len - 1);
    if (n <= 0) exit(3);
    var dir_len: usize = @intCast(n);
    while (dir_len > 0 and exe[dir_len - 1] != '/') dir_len -= 1;
    const l = list[0..api.strlen(list)];
    var start: usize = 0;
    while (start < l.len) {
        var end = start;
        while (end < l.len and l[end] != ',') end += 1;
        const name = l[start..end];
        if (name.len > 0) {
            var path: [4096 + 64]u8 = undefined;
            var sym: [96]u8 = undefined;
            _ = api.snprintf(&path, path.len, "%.*smodules/libtureen_%.*s.so", @as(c_int, @intCast(dir_len)), &exe, @as(c_int, @intCast(name.len)), name.ptr);
            _ = api.snprintf(&sym, sym.len, "tureen_module_%.*s", @as(c_int, @intCast(name.len)), name.ptr);
            const h = dlopen(@ptrCast(&path), 2); // RTLD_NOW | RTLD_LOCAL
            if (h == null) {
                _ = fprintf(stderr, "dlopen: %s\n", dlerror() orelse "?");
                exit(3);
            }
            const m: ?*const api.Module = @ptrCast(@alignCast(dlsym(h, @ptrCast(&sym))));
            if (m) |mod| initModule(mod) else {
                _ = fprintf(stderr, "dlsym: %s\n", @as([*:0]const u8, @ptrCast(&sym)));
                exit(3);
            }
        }
        start = end + 1;
    }
}

pub export fn main(argc: c_int, argv: Ptr) c_int {
    _ = argc;
    _ = argv;
    const t0 = nowNs();
    gtk_init(null, null);
    const t1 = nowNs();
    // Static modules: every entry the linker placed in the section.
    var p: [*]const api.Module = @ptrCast(&__start_tureen_mods);
    const end: [*]const api.Module = @ptrCast(&__stop_tureen_mods);
    while (@intFromPtr(p) < @intFromPtr(end)) : (p += 1) initModule(&p[0]);
    if (getenv("TUREEN_MODULES")) |list| loadDynamic(list);
    const t2 = nowNs();

    const mode: [*:0]const u8 = getenv("TUREEN_BENCH") orelse "func";
    if (strcmp(mode, "init") == 0) {
        _ = printf("INIT %lld %lld %d\n", @as(c_longlong, t1 - t0), @as(c_longlong, t2 - t1), @as(c_int, @intCast(n_mods)));
        return 0;
    }

    webkit_web_context_register_uri_scheme(webkit_web_context_get_default(), "tureen", @ptrCast(&onScheme), null, null);
    const ucm = webkit_user_content_manager_new();
    _ = g_signal_connect_data(ucm, "script-message-with-reply-received::tureen", @ptrCast(&onMsg), null, null, 0);
    _ = webkit_user_content_manager_register_script_message_handler_with_reply(ucm, "tureen", null);

    window = gtk_window_new(0);
    gtk_window_set_default_size(window, 800, 600);
    vbox = gtk_box_new(1, 0);
    gtk_container_add(window, vbox);
    const wv = webkit_web_view_new_with_user_content_manager(ucm);
    gtk_box_pack_start(vbox, wv, 1, 1, 0);
    _ = g_signal_connect_data(window, "destroy", @ptrCast(&onDestroy), null, null, 0);
    webkit_web_view_load_uri(wv, "tureen://app/index.html");
    gtk_widget_show_all(window);
    gtk_main();
    return 0;
}
