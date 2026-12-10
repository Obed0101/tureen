//! E1 Windows, candidate C: Zig core over the C shim (pal_win.c), which Zig
//! compiles itself. Mirrors win/main.c.
const html = @embedFile("index.html");

extern fn tureen_pal_run(html: [*]const u8, len: usize, mode: [*:0]const u8, cb: *const fn ([*:0]const u8) callconv(.c) c_int) c_int;
extern fn tureen_pal_now_ns() c_longlong;
extern fn getenv(name: [*:0]const u8) ?[*:0]const u8;
extern fn printf(fmt: [*:0]const u8, ...) c_int;
extern fn fflush(stream: ?*anyopaque) c_int;
extern fn strcmp(a: [*:0]const u8, b: [*:0]const u8) c_int;
extern fn strncmp(a: [*:0]const u8, b: [*:0]const u8, n: usize) c_int;

var ram_mode = false;

fn onMessage(s: [*:0]const u8) callconv(.c) c_int {
    if (strcmp(s, "ready") == 0) {
        _ = printf("READY %lld\n", tureen_pal_now_ns());
        _ = fflush(null);
    } else if (strncmp(s, "result:", 7) == 0) {
        _ = printf("RESULT %s\n", s + 7);
        _ = fflush(null);
    } else if (strcmp(s, "done") == 0) {
        return @intFromBool(!ram_mode);
    }
    return 0;
}

pub export fn main() c_int {
    const mode: [*:0]const u8 = getenv("TUREEN_BENCH") orelse "startup";
    ram_mode = strcmp(mode, "ram") == 0;
    return tureen_pal_run(html.ptr, html.len, mode, &onMessage);
}
