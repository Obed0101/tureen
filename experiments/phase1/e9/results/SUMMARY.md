# E9 Linux summary

| Binary | Raw KiB | xz KiB | Shared libraries | Checks | Startup ms | Fetch ms | Fetch peak RSS MiB | Third-party code |
|---|---:|---:|---|---|---:|---:|---:|---|
| cpp-dyn | 102 | 21 | libssl, libcrypto, libzstd, libstdc++, libgcc_s, libc | ok | 0.98 | 11.5 | 16.5 | OpenSSL, libzstd, BLAKE3 C |
| cpp-static | 7191 | 2063 | libstdc++, libgcc_s, libc | ok | 0.66 | 9.9 | 15.8 | OpenSSL, libzstd, BLAKE3 C |
| go | 6072 | 2030 | none (static) | ok | 0.74 | 11.4 | 15.2 | 5 modules |
| rust | 2621 | 876 | libgcc_s, libc | ok | 0.32 | 26.6 | 14.9 | 72 crates |
| zig | 1206 | 355 | none (static) | ok | 0.15 | 36.3 | 16.7 | std only |

Clean build times (s, dependency sources already downloaded):

- cpp_dyn_clean: 1.17
- cpp_static_link: 0.39
- go_clean: 5.55
- rust_clean: 20.22
- zig_releasesafe_clean: 16.27
