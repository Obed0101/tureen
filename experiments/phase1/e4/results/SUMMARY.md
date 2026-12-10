# E4 Linux summary

| Lang | Mechanism | Profile | Files | Raw KiB | xz KiB | Functional | Module init µs (median) | Spawn→exit ms (median) |
|---|---|---|---:|---:|---:|---|---:|---:|
| rust | dyn | minimal | 1 | 685 | 250 | ok | 18 | 59.5 |
| rust | dyn | standard | 7 | 2284 | 934 | ok | 1008 | 61.4 |
| rust | dyn | full | 10 | 4173 | 1789 | ok | 1256 | 63.8 |
| rust | kit | minimal | 1 | 1854 | 769 | ok | 5 | 60.0 |
| rust | kit | standard | 1 | 1890 | 778 | ok | 15 | 59.9 |
| rust | kit | full | 1 | 1962 | 804 | ok | 19 | 60.0 |
| rust | profile | minimal | 1 | 685 | 250 | ok | 10 | 60.2 |
| rust | profile | standard | 1 | 712 | 259 | ok | 19 | 60.8 |
| rust | profile | full | 1 | 1790 | 766 | ok | 24 | 63.5 |
| zig | dyn | minimal | 1 | 260 | 78 | ok | 8 | 59.6 |
| zig | dyn | standard | 7 | 1051 | 312 | ok | 873 | 60.5 |
| zig | dyn | full | 10 | 2360 | 881 | ok | 1225 | 60.6 |
| zig | kit | minimal | 1 | 211 | 75 | ok | 4 | 59.6 |
| zig | kit | standard | 1 | 785 | 107 | ok | 14 | 59.7 |
| zig | kit | full | 1 | 1960 | 602 | ok | 21 | 58.6 |
| zig | kitcc | minimal | 1 | 225 | 76 | ok | 6 | 60.6 |
| zig | kitcc | standard | 1 | 826 | 113 | ok | 14 | 61.3 |
| zig | kitcc | full | 1 | 2048 | 614 | ok | 21 | 60.4 |
| zig | profile | minimal | 1 | 260 | 78 | ok | 1 | 58.2 |
| zig | profile | standard | 1 | 271 | 82 | ok | 2 | 59.5 |
| zig | profile | full | 1 | 1256 | 566 | ok | 6 | 58.3 |

Build and link times (s):

- rust_profile_minimal: 47.81
- rust_profile_standard: 5.79
- rust_profile_full: 26.35
- rust_dyn_fs: 1.78
- rust_dyn_clipboard: 35.79
- rust_dyn_dialog: 2.45
- rust_dyn_shell: 1.87
- rust_dyn_notification: 1.97
- rust_dyn_menu: 2.7
- rust_dyn_store: 1.89
- rust_dyn_process: 1.94
- rust_dyn_sql: 2.75
- rust_kit_build: 62.3
- zig_profile_minimal: 5.48
- zig_profile_standard: 2.64
- zig_profile_full: 2.65
- zig_kit_objects: 17.9
- zig_dyn_fs: 2.48
- zig_dyn_clipboard: 1.35
- zig_dyn_dialog: 0.07
- zig_dyn_shell: 0.07
- zig_dyn_notification: 2.46
- zig_dyn_menu: 2.46
- zig_dyn_store: 2.51
- zig_dyn_process: 0.06
- zig_dyn_sql: 1.36
- zig_kit_link_zigcc_minimal: 2.59
- zig_kit_link_cc_minimal: 0.18
- zig_kit_link_zigcc_standard: 0.04
- zig_kit_link_cc_standard: 0.19
- zig_kit_link_zigcc_full: 0.04
- zig_kit_link_cc_full: 0.23

Link kit contents:

```json
{
  "zig": {
    "files": 11,
    "bytes": 4715010,
    "tar_xz": 708984
  },
  "rust": {
    "files": 134,
    "bytes": 203563258,
    "tar_xz": 39346992
  },
  "system_linker_packages_bytes": {
    "binutils": 1098752,
    "binutils-x86-64-linux-gnu": 6133760,
    "gcc-14": 636928,
    "gcc-14-x86-64-linux-gnu": 70103040,
    "libc6-dev": 12843008,
    "libgcc-14-dev": 17773568
  },
  "zig_tarball_bytes": 57411036
}
```
