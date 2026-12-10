//! Release options for a small Zig core that keeps ReleaseSafe checks
//! (E1 follow-up, see tls/). The root file re-exports both declarations:
//!   pub const panic = @import("tuned.zig").panic;
//!   pub const std_options = @import("tuned.zig").std_options;
//! - panic: print the message and abort, instead of the default handler with
//!   its formatting and stack-trace code (most of the ReleaseSafe size).
//! - signal_stack_size = null: no 256 KiB per-thread alternate signal stack
//!   (the thread-local block found in E1, E4 and E8).
const std = @import("std");

extern fn printf(fmt: [*:0]const u8, ...) c_int;
extern fn fflush(stream: ?*anyopaque) c_int;
extern fn abort() noreturn;

pub const panic = std.debug.FullPanic(onPanic);
pub const std_options: std.Options = .{ .signal_stack_size = null };

fn onPanic(msg: []const u8, first_trace_addr: ?usize) noreturn {
    _ = first_trace_addr;
    const n: c_int = @intCast(@min(msg.len, 4096));
    _ = printf("panic: %.*s\n", n, msg.ptr);
    _ = fflush(null);
    abort();
}
