// Zig counterpart of traps.cpp, built with -O ReleaseSafe and the tuned
// options from ../e1/zig/src/tuned.zig. Same cases and arguments.
const std = @import("std");
pub const panic = @import("tuned.zig").panic;
pub const std_options = @import("tuned.zig").std_options;

extern fn printf(fmt: [*:0]const u8, ...) c_int;

pub export fn main(argc: c_int, argv: [*][*:0]u8) c_int {
    if (argc < 3) return 2;
    const case = std.mem.span(argv[1]);
    const n = std.fmt.parseInt(usize, std.mem.span(argv[2]), 10) catch return 2;
    var sink: i64 = 0;
    if (eql(case, "vector") or eql(case, "string_view") or eql(case, "array")) {
        const a = [_]i32{ 1, 2, 3, 4 };
        const s: []const i32 = &a;
        sink = s[n];
    } else if (eql(case, "signed_add")) {
        var x: i32 = std.math.maxInt(i32) - 1;
        x += @intCast(n);
        sink = x;
    } else if (eql(case, "unsigned_add")) {
        var x: u32 = std.math.maxInt(u32) - 1;
        x += @intCast(n);
        sink = x;
    } else if (eql(case, "shift")) {
        var x: i32 = 1;
        x <<= @intCast(n);
        sink = x;
    } else if (eql(case, "memcpy")) {
        var buf: [8]u8 = undefined;
        const src: [64]u8 = @splat('x');
        @memcpy(buf[0..n], src[0..n]);
        sink = buf[0];
    } else return 2;
    std.mem.doNotOptimizeAway(sink);
    _ = printf("continued: %ld\n", @as(c_long, @intCast(sink)));
    return 0;
}

fn eql(a: []const u8, b: []const u8) bool {
    return std.mem.eql(u8, a, b);
}
