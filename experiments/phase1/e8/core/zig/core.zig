//! E8 core, candidate C (Zig): the JNI entry points the Android host calls.
//! The JNI function table is used by index (checked against jni.h by
//! jni_check.c). No standard-library formatting, to keep the code
//! independent of Zig version changes. Throwaway experiment code.
const html = @embedFile("index.html"); // copied next to this file by run.sh

const Ptr = ?*anyopaque;
/// JNIEnv* is a pointer to a pointer to the function table.
const Env = *const *const [209]?*const anyopaque;

// Indices into JNINativeInterface (JNI specification, "Interface Function Table").
const new_string_utf = 167;
const get_string_utf_length = 168;
const get_string_utf_chars = 169;
const release_string_utf_chars = 170;
const new_byte_array = 176;
const set_byte_array_region = 208;

const FnNewStringUtf = *const fn (Env, [*]const u8) callconv(.c) Ptr;
const FnGetLength = *const fn (Env, Ptr) callconv(.c) i32;
const FnGetChars = *const fn (Env, Ptr, ?*u8) callconv(.c) ?[*]const u8;
const FnRelease = *const fn (Env, Ptr, [*]const u8) callconv(.c) void;
const FnNewByteArray = *const fn (Env, i32) callconv(.c) Ptr;
const FnSetRegion = *const fn (Env, Ptr, i32, i32, [*]const u8) callconv(.c) void;

extern fn malloc(n: usize) ?[*]u8;
extern fn free(p: ?*anyopaque) void;

fn jni(env: Env, comptime index: usize, comptime T: type) T {
    return @ptrCast(@alignCast(env.*[index].?));
}

fn eql(a: []const u8, b: []const u8) bool {
    if (a.len != b.len) return false;
    for (a, b) |x, y| if (x != y) return false;
    return true;
}

fn split(s: []const u8) struct { []const u8, []const u8 } {
    for (s, 0..) |c, i| if (c == ' ') return .{ s[0..i], s[i + 1 ..] };
    return .{ s, s[s.len..] };
}

fn parseInt(s: []const u8) ?i64 {
    if (s.len == 0 or s.len > 18) return null;
    var i: usize = 0;
    const neg = s[0] == '-';
    if (neg) i = 1;
    if (i == s.len) return null;
    var v: i64 = 0;
    while (i < s.len) : (i += 1) {
        const c = s[i];
        if (c < '0' or c > '9') return null;
        v = v * 10 + @as(i64, c - '0');
    }
    return if (neg) -v else v;
}

fn put(out: [*]u8, n: usize, s: []const u8) usize {
    @memcpy(out[n..][0..s.len], s);
    return n + s.len;
}

fn putInt(out: [*]u8, n0: usize, v: i64) usize {
    var tmp: [20]u8 = undefined;
    var u: u64 = @abs(v);
    var k: usize = 0;
    while (true) {
        tmp[k] = '0' + @as(u8, @intCast(u % 10));
        k += 1;
        u /= 10;
        if (u == 0) break;
    }
    var n = n0;
    if (v < 0) n = put(out, n, "-");
    while (k > 0) {
        k -= 1;
        out[n] = tmp[k];
        n += 1;
    }
    return n;
}

/// Writes the reply for `msg` ("op arg") to `out` (at least msg.len + 32
/// bytes). Replies start with "1" (result) or "0" (error code).
fn reply(msg: []const u8, out: [*]u8) usize {
    const op, const arg = split(msg);
    if (eql(op, "echo")) return put(out, put(out, 0, "1"), arg);
    if (eql(op, "lang")) return put(out, 0, "1zig");
    if (eql(op, "add")) {
        const a, const b = split(arg);
        const x = parseInt(a) orelse return put(out, 0, "0E_INVALID_ARGUMENT");
        const y = parseInt(b) orelse return put(out, 0, "0E_INVALID_ARGUMENT");
        return putInt(out, put(out, 0, "1"), x + y);
    }
    return put(out, 0, "0E_UNSUPPORTED");
}

export fn Java_tureen_e8_Native_call(env: Env, _: Ptr, jmsg: Ptr) Ptr {
    const len: usize = @intCast(jni(env, get_string_utf_length, FnGetLength)(env, jmsg));
    const chars = jni(env, get_string_utf_chars, FnGetChars)(env, jmsg, null) orelse return null;
    defer jni(env, release_string_utf_chars, FnRelease)(env, jmsg, chars);
    const out = malloc(len + 32) orelse return null;
    defer free(@ptrCast(out));
    const n = reply(chars[0..len], out);
    out[n] = 0;
    return jni(env, new_string_utf, FnNewStringUtf)(env, out);
}

export fn Java_tureen_e8_Native_asset(env: Env, _: Ptr, jpath: Ptr) Ptr {
    const len: usize = @intCast(jni(env, get_string_utf_length, FnGetLength)(env, jpath));
    const chars = jni(env, get_string_utf_chars, FnGetChars)(env, jpath, null) orelse return null;
    defer jni(env, release_string_utf_chars, FnRelease)(env, jpath, chars);
    const path = chars[0..len];
    if (!eql(path, "/") and !eql(path, "/index.html")) return null;
    const arr = jni(env, new_byte_array, FnNewByteArray)(env, html.len);
    if (arr == null) return null;
    jni(env, set_byte_array_region, FnSetRegion)(env, arr, 0, html.len, html.ptr);
    return arr;
}

export fn JNI_OnLoad(_: Ptr, _: Ptr) i32 {
    return 0x00010006; // JNI_VERSION_1_6
}
