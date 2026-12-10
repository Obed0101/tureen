# E2 bridge specification

Both implementations ([rust/src/lib.rs](rust/src/lib.rs),
[zig/bridge.zig](zig/bridge.zig)) implement this exactly, behind one C ABI:

```c
size_t tureen_bridge_handle(const uint8_t *in, size_t len, uint8_t *out, size_t cap);
```

It returns the number of response bytes written, or 0 if the response does
not fit in `cap` (or on allocation failure). Responses must be byte-identical
across implementations; the differential check enforces this.

## Parsing

- Input over 1 MiB: `too_large`.
- JSON per RFC 8259 with these rules, otherwise `parse_error`:
  whitespace is space, tab, LF, CR; strict UTF-8 (no overlongs, surrogates
  or code points above U+10FFFF); raw bytes below 0x20 in strings rejected;
  escapes `\" \\ \/ \b \f \n \r \t \uXXXX`; a high surrogate escape must be
  followed by a low surrogate escape; a lone low surrogate is rejected;
  number grammar `-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?`, kept as
  the original token text; nesting depth at most 32 (the root container is
  depth 1); duplicate keys in any object rejected (compared after decoding);
  only whitespace after the root value.

## Envelope

Checked in this order:

1. Root is not an object: `invalid_request`, id `null`.
2. `id` missing, or not an integer token `0|[1-9][0-9]*` at most
   9007199254740991: `invalid_request`, id `null`.
3. Keys other than `id`, `op`, `args`; `op` missing or not a string; `args`
   missing or not an object: `invalid_request`.
4. `op` not one of the operations below: `unknown_op`.
5. Argument errors: `invalid_args` (unknown argument keys included).
6. Scope errors: `permission_denied`.

## Operations

| Op | Args | Value |
|---|---|---|
| `app.version` | none (empty object) | `"0.1.0"` |
| `path.join` | `parts`: 1–16 strings, each 1–255 bytes, no U+0000 | normalized join |
| `fs.readTextFile` | `path`: string, 1–4096 bytes, no U+0000, absolute | normalized path, if inside `/app/data` |
| `event.emit` | `event`: 1–64 bytes of `[a-z0-9:_-]`; `payload`: any JSON | `{"event":E,"payload":P}` |
| `clipboard.writeText` | `text`: string, at most 65,536 bytes | length in UTF-16 code units |

Normalization: split on `/`; skip empty and `.` segments; `..` removes the
previous segment. At the root of an absolute path `..` is ignored; in a
relative path with nothing to remove it is an `invalid_args` error. The
result is `/` plus segments joined by `/` for absolute paths, the joined
segments for relative ones, or `.` if empty. `path.join` joins parts with `/`
first; it is absolute if the first part starts with `/`.
`fs.readTextFile` allows exactly `/app/data` and paths starting with
`/app/data/`.

## Responses

Compact JSON, fixed key order:

- `{"id":ID,"ok":true,"value":V}`
- `{"id":ID,"ok":false,"error":{"code":"C"}}`

`ID` is the request's original token, or `null`. Strings are written with
`\"`, `\\`, `\b`, `\f`, `\n`, `\r`, `\t`, other bytes below 0x20 as `\u00xx`
(lowercase hex), everything else as raw UTF-8. Payloads are re-serialized
compactly with object keys in their original order and numbers as their
original tokens.
