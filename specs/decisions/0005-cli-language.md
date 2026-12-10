# 0005. CLI and daemon implementation language

- Status: **Accepted** (2026-12-10)
- Date: 2026-12-08, decided 2026-12-10

## Context

The `tureen` CLI is a single binary (also daemon and MCP adapter). It handles
files, network downloads, signatures, device connections and subprocesses,
but not untrusted WebView input directly. It is distributed through npm with
per-platform binaries and must start quickly.

The runtime is hardened C++ with C ABI boundaries
([ADR 0004](0004-runtime-language.md)). The host side of the device channel
uses OpenSSL 3 ([ADR 0006](0006-pairing-channel.md)).

## Options considered

1. Same language as the runtime (shared code for protocol, store, crypto).
2. Zig regardless of runtime choice (small toolchain, easy cross-compilation,
   small static binaries).
3. Rust regardless of runtime choice (mature async, TLS, mDNS, MCP SDK).
4. Go (static binaries, standard-library TLS; added with the Phase 1
   candidates on 2026-12-09).
5. TypeScript on Node/Bun (fast iteration; larger install and slower start).

The rule fixed before measuring: prefer **the same language as the
runtime**, unless Zig gives a materially smaller **and** faster CLI with
acceptable library coverage (TLS, mDNS, zstd, BLAKE3, Ed25519) without custom
cryptography.

## Evidence

Experiment E9 built the same command in C++, Go, Rust and Zig: HTTPS
download trusting a private CA, BLAKE3 hash, Ed25519 signature check, zstd
decompression ([E9 results](../../experiments/phase1/e9/RESULTS.md)). All
five binaries rejected a bad signature and an untrusted server. Linux x64,
medians of 30 runs, VERIFIED for these prototypes:

| Binary | xz KiB | Shared libraries | Startup ms | Fetch ms | Clean build s |
|---|---:|---|---:|---:|---:|
| C++, OpenSSL shared | 21 | OpenSSL, libzstd, libstdc++ | 0.98 | 11.5 | 1.2 |
| C++, OpenSSL static | 2,063 | libstdc++ | 0.66 | 9.9 | 1.6 |
| Go | 2,030 | none | 0.74 | 11.4 | 5.6 |
| Rust | 876 | libgcc_s | 0.32 | 26.6 | 20.2 |
| Zig | 355 | none | 0.15 | 36.3 | 16.3 |

- Zig is the smallest self-contained binary, but the slowest at the fetch
  task. Every binary starts in under 1 ms, so startup does not separate them.
- Zig's TLS and Ed25519 live in its standard library. We found no public
  audit of them (**no evidence**). C++ uses OpenSSL, which ADR 0006 already
  requires on the host.
- mDNS was not measured. The specs use platform APIs for it (Bonjour,
  Avahi, `DnsServiceBrowse`), reachable from every candidate through C.
- Windows and macOS were not measured (**UNVERIFIED**).

## Decision

1. **The CLI and daemon are written in hardened C++**, the runtime
   language, with the same compiler flags and checks as ADR 0004.
2. **Libraries:** OpenSSL 3 (TLS, Ed25519, device channel), the official
   BLAKE3 C code, libzstd. HTTP uses a maintained client library (libcurl
   is the default candidate); the E9 hand-written client is not reused.
3. **Release binaries are self-contained:** OpenSSL and libzstd are linked
   statically (about 2 MiB xz on Linux x64). Each target ships one npm
   package with one binary.
4. Protocol, store and verification code is shared with the runtime as C++
   libraries, not generated twice.
5. TypeScript is used for the SDK, Vite plugin and test library, not for
   the CLI binary.

## Consequences

- One native language and one toolchain per platform for runtime and CLI.
- The CLI is about 2 MiB xz, the size of a Go binary and six times the Zig
  prototype. This is a download through npm, once per platform and
  version.
- OpenSSL is a security dependency of the CLI: its updates trigger CLI
  releases (Phase 9 supply-chain work).
- Phase 4 builds the CLI; Windows and macOS sizes and startup are measured
  then.
- Revisit if a Windows or macOS build exceeds 5 MiB xz or starts in more
  than 50 ms.
