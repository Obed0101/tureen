//! E2 bridge, candidate C: hand-written parser and dispatcher in Zig.
//! Implements ../SPEC.md. Built ReleaseSafe. Throwaway experiment code.
const std = @import("std");
const Allocator = std.mem.Allocator;

const max_input = 1 << 20;
const max_depth = 32;
const max_safe_int: u64 = 9_007_199_254_740_991;

const Field = struct { key: []const u8, val: Value };
const Value = union(enum) {
    nul,
    boolean: bool,
    num: []const u8,
    str: []const u8,
    arr: []const Value,
    obj: []const Field,
};

const Err = error{ Parse, OutOfMemory };

/// Minimal growable array on an allocator (keeps the std API surface small).
fn Buf(comptime T: type) type {
    return struct {
        items: []T = &.{},
        cap: usize = 0,
        const Self = @This();
        fn append(self: *Self, a: Allocator, x: T) Allocator.Error!void {
            if (self.items.len == self.cap) {
                const new_cap = if (self.cap == 0) 8 else self.cap * 2;
                const mem = try a.alloc(T, new_cap);
                @memcpy(mem[0..self.items.len], self.items);
                self.items = mem[0..self.items.len];
                self.cap = new_cap;
            }
            self.items.len += 1;
            self.items[self.items.len - 1] = x;
        }
        fn appendSlice(self: *Self, a: Allocator, xs: []const T) Allocator.Error!void {
            for (xs) |x| try self.append(a, x);
        }
    };
}

const Parser = struct {
    b: []const u8,
    i: usize = 0,
    a: Allocator,

    fn ws(p: *Parser) void {
        while (p.i < p.b.len) : (p.i += 1) {
            switch (p.b[p.i]) {
                ' ', '\t', '\n', '\r' => {},
                else => return,
            }
        }
    }

    fn is(p: *Parser, c: u8) bool {
        return p.i < p.b.len and p.b[p.i] == c;
    }

    fn peek(p: *Parser) ?u8 {
        return if (p.i < p.b.len) p.b[p.i] else null;
    }

    fn next(p: *Parser) Err!u8 {
        const c = p.peek() orelse return error.Parse;
        p.i += 1;
        return c;
    }

    fn value(p: *Parser, depth: usize) Err!Value {
        p.ws();
        const c = p.peek() orelse return error.Parse;
        switch (c) {
            '{' => {
                if (depth + 1 > max_depth) return error.Parse;
                p.i += 1;
                var fields: Buf(Field) = .{};
                p.ws();
                if (p.is('}')) {
                    p.i += 1;
                    return .{ .obj = fields.items };
                }
                while (true) {
                    p.ws();
                    if (!p.is('"')) return error.Parse;
                    const k = try p.string();
                    for (fields.items) |f| {
                        if (std.mem.eql(u8, f.key, k)) return error.Parse;
                    }
                    p.ws();
                    if ((try p.next()) != ':') return error.Parse;
                    const v = try p.value(depth + 1);
                    try fields.append(p.a, .{ .key = k, .val = v });
                    p.ws();
                    switch (try p.next()) {
                        ',' => {},
                        '}' => return .{ .obj = fields.items },
                        else => return error.Parse,
                    }
                }
            },
            '[' => {
                if (depth + 1 > max_depth) return error.Parse;
                p.i += 1;
                var items: Buf(Value) = .{};
                p.ws();
                if (p.is(']')) {
                    p.i += 1;
                    return .{ .arr = items.items };
                }
                while (true) {
                    try items.append(p.a, try p.value(depth + 1));
                    p.ws();
                    switch (try p.next()) {
                        ',' => {},
                        ']' => return .{ .arr = items.items },
                        else => return error.Parse,
                    }
                }
            },
            '"' => return .{ .str = try p.string() },
            't' => return p.lit("true", .{ .boolean = true }),
            'f' => return p.lit("false", .{ .boolean = false }),
            'n' => return p.lit("null", .nul),
            '-', '0'...'9' => return p.number(),
            else => return error.Parse,
        }
    }

    fn lit(p: *Parser, word: []const u8, v: Value) Err!Value {
        if (!std.mem.startsWith(u8, p.b[p.i..], word)) return error.Parse;
        p.i += word.len;
        return v;
    }

    fn digits(p: *Parser) usize {
        const s = p.i;
        while (p.peek()) |c| {
            if (c < '0' or c > '9') break;
            p.i += 1;
        }
        return p.i - s;
    }

    fn number(p: *Parser) Err!Value {
        const start = p.i;
        if (p.is('-')) p.i += 1;
        const c = p.peek() orelse return error.Parse;
        if (c == '0') {
            p.i += 1;
        } else if (c >= '1' and c <= '9') {
            _ = p.digits();
        } else return error.Parse;
        if (p.is('.')) {
            p.i += 1;
            if (p.digits() == 0) return error.Parse;
        }
        if (p.is('e') or p.is('E')) {
            p.i += 1;
            if (p.is('+') or p.is('-')) p.i += 1;
            if (p.digits() == 0) return error.Parse;
        }
        return .{ .num = p.b[start..p.i] };
    }

    fn hex4(p: *Parser) Err!u32 {
        var v: u32 = 0;
        for (0..4) |_| {
            const c = try p.next();
            const d: u32 = switch (c) {
                '0'...'9' => c - '0',
                'a'...'f' => c - 'a' + 10,
                'A'...'F' => c - 'A' + 10,
                else => return error.Parse,
            };
            v = v * 16 + d;
        }
        return v;
    }

    fn string(p: *Parser) Err![]const u8 {
        p.i += 1; // opening quote
        var s: Buf(u8) = .{};
        while (true) {
            const c = try p.next();
            switch (c) {
                '"' => return s.items,
                '\\' => {
                    const e = try p.next();
                    switch (e) {
                        '"', '\\', '/' => try s.append(p.a, e),
                        'b' => try s.append(p.a, 8),
                        'f' => try s.append(p.a, 12),
                        'n' => try s.append(p.a, '\n'),
                        'r' => try s.append(p.a, '\r'),
                        't' => try s.append(p.a, '\t'),
                        'u' => {
                            var cp = try p.hex4();
                            if (cp >= 0xD800 and cp <= 0xDBFF) {
                                if ((try p.next()) != '\\' or (try p.next()) != 'u') return error.Parse;
                                const lo = try p.hex4();
                                if (lo < 0xDC00 or lo > 0xDFFF) return error.Parse;
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            } else if (cp >= 0xDC00 and cp <= 0xDFFF) return error.Parse;
                            try pushUtf8(&s, p.a, cp);
                        },
                        else => return error.Parse,
                    }
                },
                0...0x1F => return error.Parse,
                0x20...0x21, 0x23...0x5B, 0x5D...0x7F => try s.append(p.a, c),
                else => {
                    var n: usize = 0;
                    var lo: u8 = 0x80;
                    var hi: u8 = 0xBF;
                    switch (c) {
                        0xC2...0xDF => n = 1,
                        0xE0 => {
                            n = 2;
                            lo = 0xA0;
                        },
                        0xE1...0xEC, 0xEE...0xEF => n = 2,
                        0xED => {
                            n = 2;
                            hi = 0x9F;
                        },
                        0xF0 => {
                            n = 3;
                            lo = 0x90;
                        },
                        0xF1...0xF3 => n = 3,
                        0xF4 => {
                            n = 3;
                            hi = 0x8F;
                        },
                        else => return error.Parse,
                    }
                    try s.append(p.a, c);
                    for (0..n) |k| {
                        const d = try p.next();
                        const a: u8 = if (k == 0) lo else 0x80;
                        const z: u8 = if (k == 0) hi else 0xBF;
                        if (d < a or d > z) return error.Parse;
                        try s.append(p.a, d);
                    }
                },
            }
        }
    }
};

fn pushUtf8(s: *Buf(u8), a: Allocator, cp: u32) Allocator.Error!void {
    if (cp < 0x80) {
        try s.append(a, @intCast(cp));
    } else if (cp < 0x800) {
        try s.append(a, @intCast(0xC0 | (cp >> 6)));
        try s.append(a, @intCast(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        try s.append(a, @intCast(0xE0 | (cp >> 12)));
        try s.append(a, @intCast(0x80 | ((cp >> 6) & 0x3F)));
        try s.append(a, @intCast(0x80 | (cp & 0x3F)));
    } else {
        try s.append(a, @intCast(0xF0 | (cp >> 18)));
        try s.append(a, @intCast(0x80 | ((cp >> 12) & 0x3F)));
        try s.append(a, @intCast(0x80 | ((cp >> 6) & 0x3F)));
        try s.append(a, @intCast(0x80 | (cp & 0x3F)));
    }
}

fn parse(a: Allocator, b: []const u8) Err!Value {
    var p = Parser{ .b = b, .a = a };
    const v = try p.value(0);
    p.ws();
    if (p.i != b.len) return error.Parse;
    return v;
}

// ---- output -------------------------------------------------------------

const Out = struct {
    buf: Buf(u8) = .{},
    a: Allocator,
    fn raw(o: *Out, s: []const u8) Allocator.Error!void {
        try o.buf.appendSlice(o.a, s);
    }
    fn byte(o: *Out, c: u8) Allocator.Error!void {
        try o.buf.append(o.a, c);
    }
    fn str(o: *Out, s: []const u8) Allocator.Error!void {
        const hex = "0123456789abcdef";
        try o.byte('"');
        for (s) |c| {
            switch (c) {
                '"' => try o.raw("\\\""),
                '\\' => try o.raw("\\\\"),
                8 => try o.raw("\\b"),
                12 => try o.raw("\\f"),
                '\n' => try o.raw("\\n"),
                '\r' => try o.raw("\\r"),
                '\t' => try o.raw("\\t"),
                0...7, 11, 14...0x1F => {
                    try o.raw("\\u00");
                    try o.byte(hex[c >> 4]);
                    try o.byte(hex[c & 15]);
                },
                else => try o.byte(c),
            }
        }
        try o.byte('"');
    }
    fn value(o: *Out, v: Value) Allocator.Error!void {
        switch (v) {
            .nul => try o.raw("null"),
            .boolean => |b| try o.raw(if (b) "true" else "false"),
            .num => |t| try o.raw(t),
            .str => |s| try o.str(s),
            .arr => |items| {
                try o.byte('[');
                for (items, 0..) |x, i| {
                    if (i > 0) try o.byte(',');
                    try o.value(x);
                }
                try o.byte(']');
            },
            .obj => |fields| {
                try o.byte('{');
                for (fields, 0..) |f, i| {
                    if (i > 0) try o.byte(',');
                    try o.str(f.key);
                    try o.byte(':');
                    try o.value(f.val);
                }
                try o.byte('}');
            },
        }
    }
    fn uint(o: *Out, n: usize) Allocator.Error!void {
        var tmp: [20]u8 = undefined;
        var i: usize = tmp.len;
        var v = n;
        while (true) {
            i -= 1;
            tmp[i] = '0' + @as(u8, @intCast(v % 10));
            v /= 10;
            if (v == 0) break;
        }
        try o.raw(tmp[i..]);
    }
};

fn okStart(o: *Out, id: []const u8) Allocator.Error!void {
    try o.raw("{\"id\":");
    try o.raw(id);
    try o.raw(",\"ok\":true,\"value\":");
}

fn respondErr(a: Allocator, id: ?[]const u8, code: []const u8) Allocator.Error![]const u8 {
    var o = Out{ .a = a };
    try o.raw("{\"id\":");
    try o.raw(id orelse "null");
    try o.raw(",\"ok\":false,\"error\":{\"code\":\"");
    try o.raw(code);
    try o.raw("\"}}");
    return o.buf.items;
}

// ---- dispatch -----------------------------------------------------------

fn get(fields: []const Field, key: []const u8) ?Value {
    for (fields) |f| {
        if (std.mem.eql(u8, f.key, key)) return f.val;
    }
    return null;
}

fn only(fields: []const Field, allowed: []const []const u8) bool {
    outer: for (fields) |f| {
        for (allowed) |k| {
            if (std.mem.eql(u8, f.key, k)) continue :outer;
        }
        return false;
    }
    return true;
}

fn isSafeId(t: []const u8) bool {
    if (t.len == 0 or t.len > 16) return false;
    if (t[0] == '0' and t.len > 1) return false;
    var v: u64 = 0;
    for (t) |c| {
        if (c < '0' or c > '9') return false;
        v = v * 10 + (c - '0');
    }
    return v <= max_safe_int;
}

fn hasNul(s: []const u8) bool {
    return std.mem.indexOfScalar(u8, s, 0) != null;
}

fn normalize(a: Allocator, p: []const u8) Allocator.Error!?[]const u8 {
    const absolute = p.len > 0 and p[0] == '/';
    var stack: Buf([]const u8) = .{};
    var it = std.mem.splitScalar(u8, p, '/');
    while (it.next()) |seg| {
        if (seg.len == 0 or std.mem.eql(u8, seg, ".")) continue;
        if (std.mem.eql(u8, seg, "..")) {
            if (stack.items.len > 0) {
                stack.items.len -= 1;
            } else if (!absolute) return null;
        } else try stack.append(a, seg);
    }
    var out: Buf(u8) = .{};
    if (absolute) {
        try out.append(a, '/');
    } else if (stack.items.len == 0) try out.append(a, '.');
    for (stack.items, 0..) |seg, i| {
        if (i > 0) try out.append(a, '/');
        try out.appendSlice(a, seg);
    }
    return out.items;
}

fn utf16Len(s: []const u8) usize {
    var n: usize = 0;
    for (s) |c| {
        if (c & 0xC0 != 0x80) n += 1;
        if (c >= 0xF0) n += 1;
    }
    return n;
}

fn eventNameOk(s: []const u8) bool {
    if (s.len == 0 or s.len > 64) return false;
    for (s) |c| {
        const ok = (c >= 'a' and c <= 'z') or (c >= '0' and c <= '9') or c == ':' or c == '_' or c == '-';
        if (!ok) return false;
    }
    return true;
}

fn handle(a: Allocator, input: []const u8) Allocator.Error![]const u8 {
    if (input.len > max_input) return respondErr(a, null, "too_large");
    const root = parse(a, input) catch |e| switch (e) {
        error.Parse => return respondErr(a, null, "parse_error"),
        error.OutOfMemory => return error.OutOfMemory,
    };
    const fields = switch (root) {
        .obj => |f| f,
        else => return respondErr(a, null, "invalid_request"),
    };
    const id: []const u8 = blk: {
        const v = get(fields, "id") orelse return respondErr(a, null, "invalid_request");
        switch (v) {
            .num => |t| if (isSafeId(t)) break :blk t,
            else => {},
        }
        return respondErr(a, null, "invalid_request");
    };
    if (!only(fields, &.{ "id", "op", "args" })) return respondErr(a, id, "invalid_request");
    const op = switch (get(fields, "op") orelse return respondErr(a, id, "invalid_request")) {
        .str => |s| s,
        else => return respondErr(a, id, "invalid_request"),
    };
    const args = switch (get(fields, "args") orelse return respondErr(a, id, "invalid_request")) {
        .obj => |f| f,
        else => return respondErr(a, id, "invalid_request"),
    };

    var o = Out{ .a = a };
    if (std.mem.eql(u8, op, "app.version")) {
        if (args.len != 0) return respondErr(a, id, "invalid_args");
        try okStart(&o, id);
        try o.str("0.1.0");
    } else if (std.mem.eql(u8, op, "path.join")) {
        if (!only(args, &.{"parts"})) return respondErr(a, id, "invalid_args");
        const parts = switch (get(args, "parts") orelse return respondErr(a, id, "invalid_args")) {
            .arr => |p| p,
            else => return respondErr(a, id, "invalid_args"),
        };
        if (parts.len == 0 or parts.len > 16) return respondErr(a, id, "invalid_args");
        var joined: Buf(u8) = .{};
        for (parts, 0..) |part, i| {
            const s = switch (part) {
                .str => |s| s,
                else => return respondErr(a, id, "invalid_args"),
            };
            if (s.len == 0 or s.len > 255 or hasNul(s)) return respondErr(a, id, "invalid_args");
            if (i > 0) try joined.append(a, '/');
            try joined.appendSlice(a, s);
        }
        const n = (try normalize(a, joined.items)) orelse return respondErr(a, id, "invalid_args");
        try okStart(&o, id);
        try o.str(n);
    } else if (std.mem.eql(u8, op, "fs.readTextFile")) {
        if (!only(args, &.{"path"})) return respondErr(a, id, "invalid_args");
        const path = switch (get(args, "path") orelse return respondErr(a, id, "invalid_args")) {
            .str => |s| s,
            else => return respondErr(a, id, "invalid_args"),
        };
        if (path.len == 0 or path.len > 4096 or hasNul(path) or path[0] != '/') return respondErr(a, id, "invalid_args");
        const n = (try normalize(a, path)) orelse return respondErr(a, id, "invalid_args");
        if (!(std.mem.eql(u8, n, "/app/data") or std.mem.startsWith(u8, n, "/app/data/")))
            return respondErr(a, id, "permission_denied");
        try okStart(&o, id);
        try o.str(n);
    } else if (std.mem.eql(u8, op, "event.emit")) {
        if (!only(args, &.{ "event", "payload" })) return respondErr(a, id, "invalid_args");
        const ev = switch (get(args, "event") orelse return respondErr(a, id, "invalid_args")) {
            .str => |s| s,
            else => return respondErr(a, id, "invalid_args"),
        };
        if (!eventNameOk(ev)) return respondErr(a, id, "invalid_args");
        const payload = get(args, "payload") orelse return respondErr(a, id, "invalid_args");
        try okStart(&o, id);
        try o.raw("{\"event\":");
        try o.str(ev);
        try o.raw(",\"payload\":");
        try o.value(payload);
        try o.byte('}');
    } else if (std.mem.eql(u8, op, "clipboard.writeText")) {
        if (!only(args, &.{"text"})) return respondErr(a, id, "invalid_args");
        const text = switch (get(args, "text") orelse return respondErr(a, id, "invalid_args")) {
            .str => |s| s,
            else => return respondErr(a, id, "invalid_args"),
        };
        if (text.len > 65536) return respondErr(a, id, "invalid_args");
        try okStart(&o, id);
        try o.uint(utf16Len(text));
    } else return respondErr(a, id, "unknown_op");
    try o.byte('}');
    return o.buf.items;
}

export fn tureen_bridge_handle(inp: [*]const u8, len: usize, out: [*]u8, cap: usize) usize {
    var arena = std.heap.ArenaAllocator.init(std.heap.c_allocator);
    defer arena.deinit();
    const resp = handle(arena.allocator(), inp[0..len]) catch return 0;
    if (resp.len > cap) return 0;
    @memcpy(out[0..resp.len], resp);
    return resp.len;
}
