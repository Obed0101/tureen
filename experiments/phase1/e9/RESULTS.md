# E9 Results: CLI prototype (Linux)

Status: **Linux done** (2026-12-10). Feeds
[ADR 0005](../../../specs/decisions/0005-cli-language.md). Windows and macOS
were not measured.

## What was built

The same small command in C++, Go, Rust and Zig. It does the security-relevant
part of `tureen` that downloads a runtime from the store
([RUNTIME_DISTRIBUTION](../../../specs/core/RUNTIME_DISTRIBUTION.md)):

```text
tureen-e9 --version
tureen-e9 fetch <https-url> <ca.pem> <ed25519-pubkey-hex> <sig-hex> <out>
```

1. Download over HTTPS, trusting only the given CA (TLS 1.3 server).
2. Hash the body with BLAKE3 and print the digest.
3. Verify an Ed25519 signature over the 32-byte digest; exit 3 if it fails.
4. Decompress zstd and write the file.

No prototype contains custom cryptography.

| Binary | TLS | BLAKE3 | Ed25519 | zstd | Build |
|---|---|---|---|---|---|
| `cpp-dyn` | OpenSSL 3.5 (system, shared) | official C code 1.8.9 | OpenSSL | libzstd 1.5.7 (shared) | hardened C++ flags as ADR 0004, LTO |
| `cpp-static` | same, linked statically | same | same | same, static | same |
| `go` | Go standard library | `zeebo/blake3` 0.3.0 | standard library | `klauspost/compress` 1.20.5 | Go 1.27.5, `CGO_ENABLED=0`, `-s -w` |
| `rust` | `ureq` 3.6 with rustls 0.23 | `blake3` 1.8.9 | `ed25519-dalek` 3.0 | `zstd` crate (C libzstd 1.6.0) | Rust 1.100.1, `opt-level = "s"`, LTO, `panic = "abort"` |
| `zig` | Zig standard library | standard library | standard library | standard library | Zig 0.17.1, `ReleaseSafe` |

The C++ HTTP client is minimal (one request, `Content-Length` or
close-delimited body). A product would use libcurl; that would add size to
both C++ builds.

Scripts: [run.sh](run.sh), [measure.py](measure.py),
[summary.py](summary.py). Fixture: a 4 MiB payload compressed with
`zstd -19`, signed with `openssl pkeyutl -rawin`, served by a local Python
HTTPS server limited to TLS 1.3, with a private P-256 CA. Run on a
disposable Debian 13 builder, 4 vCPUs, 8 GB
([results/probe.txt](results/probe.txt),
[results/toolchains.json](results/toolchains.json)).

## Checks

Every binary passed all three checks (VERIFIED,
[results/measure.json](results/measure.json)):

- **good:** correct digest printed, payload written byte for byte.
- **bad signature:** one flipped bit, exit code 3, no output file.
- **untrusted server:** the client is given a different CA; it exits with
  an error before printing a digest and writes no file.

## Numbers

30 runs after warm-ups; medians
([results/SUMMARY.md](results/SUMMARY.md)).

| Binary | Raw KiB | xz KiB | Shared libraries | Startup ms | Fetch ms | Fetch peak RSS MiB | Third-party code |
|---|---:|---:|---|---:|---:|---:|---|
| `cpp-dyn` | 102 | 21 | libssl, libcrypto, libzstd, libstdc++, libgcc_s, libc | 0.98 | 11.5 | 16.5 | OpenSSL, libzstd, BLAKE3 C |
| `cpp-static` | 7,191 | 2,063 | libstdc++, libgcc_s, libc | 0.66 | 9.9 | 15.8 | OpenSSL, libzstd, BLAKE3 C |
| `go` | 6,072 | 2,030 | none (static) | 0.74 | 11.4 | 15.2 | 5 modules |
| `rust` | 2,621 | 876 | libgcc_s, libc | 0.32 | 26.6 | 14.9 | 72 crates |
| `zig` | 1,206 | 355 | none (static) | 0.15 | 36.3 | 16.7 | standard library only |

Clean build times, dependency sources already downloaded
([results/build-times.json](results/build-times.json)): C++ 1.2 s
(+0.4 s for the static link), Go 5.6 s, Zig 16.3 s, Rust 20.2 s.

- **Startup** is `--version`, spawn to exit. Every binary starts in under
  1 ms.
- **Fetch** is the whole command against the local server: TLS handshake,
  4 MiB download, BLAKE3, Ed25519, decompression and write.
- **Peak RSS** comes from GNU `time`. A first version read `wait4` in the
  Python harness. Exec copies the parent's memory high-water mark into the
  child, so it reported the harness's memory (82–156 MiB). That run was
  discarded.
- **Third-party code:** Go counts the module graph from `go list -m all`
  ([results/go-modules.txt](results/go-modules.txt)), including test-only
  modules. Rust counts packages in
  [results/Cargo.lock](results/Cargo.lock). The lock file lists both `ring`
  and `aws-lc-rs`; which one rustls uses in the binary was not checked.

## Reading

- **Zig gives the smallest self-contained binary** (355 KiB xz) and the
  fastest start, but the slowest fetch: 36 ms against 10 ms for static C++.
  The work is TLS, hashing and decompression of 4 MiB; which step is slower
  was not profiled.
- **Static C++ with OpenSSL is about as large as Go** (2 MiB xz) and the
  fastest fetch. The dynamic C++ build shows the CLI code itself is small
  (21 KiB xz); the size is OpenSSL and libzstd.
- **Library coverage:** C++ uses OpenSSL, the library
  [ADR 0006](../../../specs/decisions/0006-pairing-channel.md) already
  chose for the host side of pairing. Zig's TLS and Ed25519 are part of its
  standard library; we found no public audit of them (**no evidence**).
  mDNS was not part of E9; the specs use platform APIs for it
  ([REMOTE_DEVELOPMENT](../../../specs/devloop/REMOTE_DEVELOPMENT.md)),
  which every candidate reaches through C.
- The ADR 0005 rule was "same language as the runtime unless Zig is
  materially smaller **and** faster with acceptable library coverage".
  Zig is smaller, not faster at the main task, and its cryptography has no
  public audit. The rule selects C++.

## Limits

- Linux x64 only. Windows (Schannel or OpenSSL) and macOS (Network
  framework or OpenSSL) builds were not measured (**UNVERIFIED**).
- Local server, no network latency. Real downloads are dominated by the
  network; fetch time here measures CPU work.
- One payload size (4 MiB). The runtime artifacts in E1 and E4 are smaller.
- `cpp-static` links libstdc++ dynamically and was built against the
  builder's glibc; a release build follows
  [TARGET_MATRIX](../../../specs/product/TARGET_MATRIX.md) (glibc 2.35).
- The prototypes have no npm packaging, daemon, mDNS or MCP code.
