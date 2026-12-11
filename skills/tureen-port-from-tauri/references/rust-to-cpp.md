# Rust commands to C++ operations

Use this only for commands that cannot move to TypeScript or to a declared
process command. Native operations run in a custom host that links the
runtime (see `runtime/apps/hello/main.cpp`); the prebuilt runtime does not
load them. API: `runtime/src/core/runtime.h` and `runtime/src/core/json.h`.

## Shape of a handler

```cpp
rt.register_op("notes.saveNote", tureen::OpOptions{}, [&rt, &store](tureen::Request &r) {
  const tureen::json::Value *title = r.args.get("title");
  if (!title || !title->is_string()) {
    r.responder.respond(tureen::Result::error(tureen::code::kInvalidArgument, "title must be a string"));
    return;
  }
  r.responder.respond(tureen::Result::ok(tureen::json::Value::number(store.add(title->text()))));
});
```

- Respond exactly once. Extra responses and responses after cancellation are
  dropped.
- `r.args` is always an object. With the definition copied to
  `runtime/ops/<module>.json` and the `generate` target run, the runtime
  validates types and required keys and checks the permission before the
  handler runs. Without a definition the operation needs **no permission**:
  validate every argument yourself.
- `r.window_id` is the calling window; `rt.window_info(r.window_id)` gives
  its label.

## Type equivalents

| Rust | Definition schema | C++ |
| --- | --- | --- |
| `String`, `&str`, `PathBuf` | `{"type":"string"}` | `v->text()` (`const std::string &`) |
| `bool` | `boolean` | `v->as_bool()` |
| `i32`, `u64`, `usize` | `integer` | `v->as_int()` returns `std::optional<int64_t>` within ±(2^53-1) |
| `f32`, `f64` | `number` | `std::strtod(v->text().c_str(), nullptr)`; there is no `as_double` |
| `Option<T>` | omit from `required` | `r.args.get("k")` returns `nullptr` when absent |
| `Vec<T>` | `array` with `items` | `v->items()` |
| struct, `HashMap<String, T>` | `object` with `properties` | `v->get("field")`, `v->fields()` |
| `serde_json::Value` | `{}` (any) | `const json::Value &` |
| `()` | `null` | `Result::ok()` |
| `tauri::ipc::Response` (bytes) | result `bytes` | `Result::binary(std::string)` |
| `tauri::ipc::Request` body | `"body": true` | `r.body` (`std::string_view`), page: `invokeBinary` |

Build results with `json::Value::object()` and `set(key, value)` (it
appends; do not set a key twice), `json::Value::array()` and `push`,
`json::Value::string`, `json::Value::number(int64_t)`,
`json::Value::number_token("1.5")`, `json::Value::boolean`.
`json::write(value)` serializes; `json::parse(text)` returns `.ok()` and
`.value`.

## Results and errors

| Rust | C++ |
| --- | --- |
| `Ok(v)` | `Result::ok(v)` |
| `Err(e)` with a message | `Result::error(code::kIo, message)`; pick the code from the list below |
| `?` on I/O | check each call; `std::error_code` overloads of `std::filesystem` do not throw |
| `panic!` / `unwrap` | never; an exception escaping a handler is a bug |

Codes: `kInvalidArgument`, `kNotFound`, `kAlreadyExists`, `kPermissionDenied`,
`kUnsupported`, `kCancelled`, `kTimeout`, `kLimit`, `kIo`, `kNetwork`,
`kBusy`, `kInternal`. The page sees `TureenError.code` as `E_*`. Pass
structured data as the third argument (`details`), never secrets.

## async, threads and state

| Tauri | Tureen |
| --- | --- |
| `async fn` command or `#[tauri::command(async)]` | `OpOptions{true, 0}` (`blocking`): runs on the task pool |
| synchronous command | `OpOptions{}`: runs on the main thread; keep it short |
| `tauri::async_runtime::spawn` | `rt.submit(fn)`; keep `r.responder` and respond later |
| `State<'_, T>` / `app.manage(T)` | An object owned by `main()` and captured by reference; guard it with `std::mutex` if blocking handlers use it |
| `AppHandle`, `Window` parameters | `rt` and `r.window_id` |
| cancellation (dropped future) | `r.cancel.cancelled()` in loops, or `r.responder.on_cancel(fn)` on the main thread |
| `app.emit(name, payload)` | `rt.emit(0, name, payload)` (all windows) or `rt.emit(window_id, ...)` |
| `app.listen(name, f)` | `rt.on_event(name, [](uint64_t window, const json::Value &payload) { ... })`; the page sends with `emitToNative` |
| `Channel<T>` | `rt.emit` per message, or `rt.open_stream(window_id, producer)` and `stream(id)` in the page |

`respond()` is thread-safe. Other `Runtime` methods that change windows
belong on the main thread: use `Runtime::post_main`.

## Files and scopes

Tauri's `fs` scope does not protect `std::fs` in a command, and Tureen's
does not protect `std::filesystem` in a handler. Before touching a path that
came from the page:

```cpp
auto d = rt.check_scope(r.window_id, "fs:read", "fs", "path", path);
if (!d.allowed) { r.responder.respond(rt.denied(d)); return; }
```

Prefer moving file work to the page with the `fs` module, where the runtime
applies the scope itself.

## Wiring the stubs

1. Copy `tureen-port/ops/<module>.json` to `runtime/ops/` in a runtime
   checkout and run the `generate` target. Commit nothing under
   `runtime/src/generated/`, `sdk/api/src/` or `docs/reference/` by hand.
2. Add `tureen-port/native/<module>_ops.cpp` to a host executable and call
   `<module>_ops::register_ops(rt)` before `rt.run()`.
3. Grant `<module>:<command>` permissions in `tureen.json`.
4. Until the host exists, test the page with `app.mock("<module>.<op>", value)`.
5. With `--stubs`, `tureen-shim/commands.ts` sends each command to its
   operation; the page keeps calling `invoke("save_note")` through the core
   shim.
