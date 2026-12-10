# E4 C++ summary

| Mechanism | Profile | Files | Raw KiB | xz KiB | Functional | Module init µs (median) | Spawn→exit ms (median) |
|---|---|---:|---:|---:|---|---:|---:|
| dyn | minimal | 1 | 26 | 8 | ok | 13 | 48.2 |
| dyn | standard | 7 | 111 | 24 | ok | 736 | 48.3 |
| dyn | full | 10 | 1225 | 532 | ok | 1131 | 49.9 |
| kit | minimal | 1 | 26 | 8 | ok | 5 | 48.6 |
| kit | standard | 1 | 42 | 13 | ok | 5 | 48.9 |
| kit | full | 1 | 1114 | 515 | ok | 8 | 48.4 |
| profile | minimal | 1 | 26 | 8 | ok | 3 | 48.5 |
| profile | standard | 1 | 42 | 12 | ok | 4 | 49.9 |
| profile | full | 1 | 1114 | 514 | ok | 7 | 48.8 |

Build and link times (s):

- cpp_sqlite_object: 16.46
- cpp_profile_minimal: 0.74
- cpp_profile_standard: 1.88
- cpp_profile_full: 2.19
- cpp_kit_objects: 1.99
- cpp_kit_link_minimal: 0.15
- cpp_kit_link_standard: 0.13
- cpp_kit_link_full: 0.17
- cpp_dyn_fs: 0.33
- cpp_dyn_clipboard: 0.3
- cpp_dyn_dialog: 0.32
- cpp_dyn_shell: 0.21
- cpp_dyn_notification: 0.28
- cpp_dyn_menu: 0.38
- cpp_dyn_store: 0.19
- cpp_dyn_process: 0.17
- cpp_dyn_sql: 0.18
