// E9 CLI prototype, Zig 0.17. Same behaviour as ../cpp/main.cpp. Throwaway
// code. Libraries: Zig standard library only (std.http + std.crypto.tls,
// std.crypto Ed25519 and BLAKE3, std.compress.zstd). Zig's TLS client also
// speaks TLS 1.2; the test server only offers TLS 1.3.
const std = @import("std");
const Io = std.Io;
const Ed25519 = std.crypto.sign.Ed25519;
const Blake3 = std.crypto.hash.Blake3;
const zstd = std.compress.zstd;

const max_body = 256 << 20;

fn fail(code: u8, what: []const u8, err: anytype) noreturn {
    std.debug.print("error: {s}: {any}\n", .{ what, err });
    std.process.exit(code);
}

pub fn main(init: std.process.Init) !void {
    const arena = init.arena.allocator();
    const io = init.io;
    const args = try init.minimal.args.toSlice(arena);
    var out_buf: [256]u8 = undefined;
    var stdout_w: Io.File.Writer = .init(.stdout(), io, &out_buf);
    const out = &stdout_w.interface;

    if (args.len == 2 and std.mem.eql(u8, args[1], "--version")) {
        try out.writeAll("tureen-e9 zig 0.0.0\n");
        try out.flush();
        return;
    }
    if (args.len != 7 or !std.mem.eql(u8, args[1], "fetch")) {
        std.debug.print("usage: tureen-e9 fetch <url> <ca.pem> <pubkey-hex> <sig-hex> <out>\n", .{});
        std.process.exit(64);
    }
    var pub_bytes: [32]u8 = undefined;
    var sig_bytes: [64]u8 = undefined;
    if (args[4].len != 64 or args[5].len != 128) fail(64, "bad arguments", error.Length);
    _ = std.fmt.hexToBytes(&pub_bytes, args[4]) catch |e| fail(64, "bad arguments", e);
    _ = std.fmt.hexToBytes(&sig_bytes, args[5]) catch |e| fail(64, "bad arguments", e);

    var client: std.http.Client = .{ .allocator = arena, .io = io };
    defer client.deinit();
    // Trust only the given CA: fill the bundle and set `now` so the client
    // does not rescan the system store.
    const now = Io.Clock.real.now(io);
    client.ca_bundle.addCertsFromFilePath(arena, io, now, .cwd(), args[3]) catch |e| fail(2, "load CA", e);
    client.now = now;

    var body_w: Io.Writer.Allocating = .init(arena);
    const res = client.fetch(.{
        .location = .{ .url = args[2] },
        .response_writer = &body_w.writer,
    }) catch |e| fail(4, "GET", e);
    if (res.status != .ok) fail(4, "HTTP status", res.status);
    const body = body_w.written();
    if (body.len > max_body) fail(4, "read body", error.TooLarge);

    var hash: [32]u8 = undefined;
    Blake3.hash(body, &hash, .{});
    try out.print("blake3 {s}\n", .{std.fmt.bytesToHex(hash, .lower)});
    try out.flush();

    const pk = Ed25519.PublicKey.fromBytes(pub_bytes) catch |e| fail(3, "public key", e);
    const sig = Ed25519.Signature.fromBytes(sig_bytes);
    sig.verify(&hash, pk) catch |e| fail(3, "signature verification failed", e);

    var in: Io.Reader = .fixed(body);
    // Zig allocates the whole window up front, so it keeps the default 8 MiB
    // window; the other prototypes cap the window at 128 MiB and allocate as
    // needed. The test payload's window is smaller than 8 MiB.
    const dec_buf = try arena.alloc(u8, zstd.default_window_len + zstd.block_size_max);
    var dec: zstd.Decompress = .init(&in, dec_buf, .{});
    const plain = dec.reader.allocRemaining(arena, .unlimited) catch |e| fail(5, "zstd", e);
    Io.Dir.cwd().writeFile(io, .{ .sub_path = args[6], .data = plain }) catch |e| fail(5, "write output", e);
    try out.print("size {d}\n", .{plain.len});
    try out.flush();
}
