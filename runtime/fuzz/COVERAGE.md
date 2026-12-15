# Parser campaign

The [Linux fuzz stage](../ci/linux.sh) discovers `fuzz_*.cpp` in this
directory. Each row names the suffix of the executable and its checked-in
seed directory. **Empty** means no versioned seeds: libFuzzer starts from
an empty input. IPC harnesses use the fake PAL, not a live WebView.

| Harness | Input and check | Seed corpus |
|---|---|---|
| distribution | Artifact manifest, lockfile, size, URL, HTTP response and minisign text; parse or verify offline | [distribution](corpus/distribution/) |
| envelope | Up to 16 newline-separated IPC messages; check each ticket receives a reply | Empty |
| json | Arbitrary bytes; accepted JSON must round-trip and serialize to UTF-8 | Empty |
| mcp | JSON tool arguments checked against the MCP catalog; no dispatch | [mcp](corpus/mcp/) |
| mcp_frame | Stream of stdio frame bytes; returned lines must respect the configured limit | Empty |
| migrate | Source text processed by both JavaScript migration analyzers; no source execution | [migrate](corpus/migrate/) |
| modconfig | Tray PNG header, module settings JSON and optional deep-link argument | [modconfig](corpus/modconfig/) |
| pack | Binary asset pack, index, offsets, paths and stored data; parse and repack | Empty |
| pairing | Bounded pairing offer text with a fixed clock; no device connection | [pairing](corpus/pairing/) |
| path | Asset paths, app URLs, query parameters, operation names and MIME suffixes | Empty |
| policy | Manifest, glob pattern plus candidate, URL scope and path normalization | [policy](corpus/policy/) |
| replay | JSON recording validated as a replay tape; no playback | [replay](corpus/replay/) |
| scheme | Method byte, relative URL and optional newline-delimited body; exercise fake requests and stream reads | Empty |
| sidecar | 16-byte sidecar frame header plus control payload; strict header/size limits, control JSON round-trip and plugin manifest/ops parsing | [sidecar](corpus/sidecar/) |
| session | Session registration, replies and base64 screenshots decoded in memory | [session](corpus/session/) |
| source_map | Source map JSON or raw mappings string supplied to the VLQ decoder | [source_map](corpus/source_map/) |
| update | Update manifest body, app identity, target and file records; no signing or installation | [update](corpus/update/) |
| worker | Worker job document parsed without starting a build | [worker](corpus/worker/) |

## Nightly evidence

The [nightly workflow](../../.github/workflows/nightly-fuzz.yml) assigns
sorted targets round-robin to four shards (at most five targets per shard
for this inventory). Each target gets ten minutes with ASan and UBSan,
a 4096-byte input limit and a ten-second per-input timeout.

Each shard retains `fuzz.txt`, target-specific failure artifacts (if any)
and one `fuzz-deltas/<target>.tar.gz` per successful merge for 30 days.
The report distinguishes passes, failures, interrupted and unstarted targets.
A pass records execution and coverage counters and the number of new files.
The merge starts with the checked-in seeds and selects only new inputs that
add features; an empty archive is a valid delta. Review the inputs before
adding them to the target's seed directory. CI never commits generated data.

**UNVERIFIED:** the complete hosted nightly until all four artifacts for
one run show every target passed. The [historical smoke run](../results/linux/fuzz.txt)
covers six targets only.

## Exclusions

This campaign does not exercise live networks, TLS internals, key storage,
device pairing sessions, worker execution, updates on disk, OS WebViews or
graphics codecs. Native platform and end-to-end tests are separate gates.
The inventory describes harness inputs, not exhaustive parser coverage or
an independent security audit.
