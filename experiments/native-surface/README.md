# Native Surface Spikes (S0, ADR 0017)

Status: **S0a macOS run, gate failed** (2026-12-15). See [RESULTS.md](RESULTS.md).
Feature **rejected** for the current cross-platform scope; S0b (Linux),
S0c (Windows) and S0d (data plane) were not run.

These are throwaway prototypes for
[NATIVE_SURFACES](../../specs/core/NATIVE_SURFACES.md#outcome-2026-12-15).
They are not the Tureen runtime and must not be copied into it. A spike only
answers the platform gate it names; no result generalizes to another target.

## S0a macOS: public-API WKWebView transparency

Question: can a `WKWebView` composite transparently over a sibling
`CAMetalLayer`-backed view using public AppKit/WebKit APIs only, while DOM
content stays above the layer?

Run on a logged-in Apple silicon GUI session (does not need root):

```sh
sh experiments/native-surface/run_s0a.sh 0   # public APIs only
sh experiments/native-surface/run_s0a.sh 1   # diagnostic private KVC control, rejected for Tureen
```

The spike opens a 400x300 window, renders solid green into the underlying
`CAMetalLayer` with Metal, loads a transparent HTML page with one opaque blue
DOM panel, captures the window and prints sampled pixel bytes. It uses the
obsolete `CGWindowListCreateImage` symbol via `dlsym` only as a screenshot
oracle for the prototype; the runtime does not use it.
