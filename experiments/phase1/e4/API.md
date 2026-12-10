# E4 module ABI

All three mechanisms (profiles, link kit, loadable modules) use the same
module source. A module talks to the core only through this C ABI, so the
same object can be linked statically or loaded with `dlopen`.

```c
typedef struct tureen_reply tureen_reply;            /* opaque, owned by the core */
typedef void (*tureen_handler)(const uint8_t *arg, size_t len, tureen_reply *r);

typedef struct {
  uint32_t abi;                                      /* 1 */
  void  (*register_op)(const char *name, tureen_handler h);
  void  (*reply)(tureen_reply *r, int ok, const uint8_t *data, size_t len);
  void *(*main_window)(void);                        /* GtkWindow* */
  void *(*main_box)(void);                           /* vertical GtkBox* */
} tureen_api;

typedef struct {
  uint32_t abi;                                      /* 1 */
  const char *name;
  void (*init)(const tureen_api *api);
} tureen_module;
```

- Each module defines `tureen_module tureen_module_<name>` in the linker
  section `tureen_mods`. A statically linked core walks that section from
  `__start_tureen_mods` to `__stop_tureen_mods`, so selecting modules is
  only a matter of which objects are linked (no generated registry).
- A loadable module is the same code built as a shared library
  `modules/libtureen_<name>.so`; the core loads the names listed in
  `TUREEN_MODULES` and calls `dlsym("tureen_module_<name>")->init`.
- The core registers its own `core` entry, so the section is never empty.

Messages from the page are `id \n op \n arg`; replies are `ok` plus a
string. Arguments with several fields are separated by `\n`. The IPC
encoding is deliberately trivial: JSON parsing is measured in E2 and E6, and
E4 only compares how modules are selected and shipped.
