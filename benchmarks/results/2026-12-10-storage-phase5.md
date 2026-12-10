# Storage benchmark, Phase 5 store, Linux

Date: 2026-12-10. Scope: Tureen only. This report makes **no comparison**
with other frameworks; their footprint was **not measured**.

Method: [BENCHMARK_METHODOLOGY](../../specs/BENCHMARK_METHODOLOGY.md#storage).
Script: [`ci/storage_bench.py`](../../runtime/ci/storage_bench.py).
Runner: `ci/linux.sh` with the `dist` stage.
Raw data: [storage.json](../../runtime/results/linux/storage.json),
[storage.txt](../../runtime/results/linux/storage.txt).

## Machine

| Item | Value |
|---|---|
| Builder | Disposable cloud VM, 4 vCPU, 7964 MiB, x86_64 |
| OS | Debian 13 (trixie), Linux 6.18 |
| Filesystem | ext2/ext3 family as reported by `stat -f`, **no reflink** |
| Runtime | `tureen-runtime` 0.5.0, release flavor, stripped: 547,032 B |

Full details: [probe.txt](../../runtime/results/linux/probe.txt). The
builder is not one of the
[reference machines](../../specs/BENCHMARK_METHODOLOGY.md#reference-machines).
A filesystem with reflink support was **not measured**.

## Method

1. A signed release origin in a local directory, built with
   `tureen-release` and a throwaway minisign key.
2. 50 projects from `tureen create`; for each, `tureen runtime fetch
   --project` and `tureen build --offline`.
3. Scaling: 1, 5, 10 and 20 projects, each pinned to a different synthetic
   runtime version of the same size class.
4. Cleanup: delete 25 of the 50 projects, run `tureen cache gc`, then run
   `tureen clean` in the other 25.

Sizes come from `du`, apparent (`--apparent-size --block-size=1`) and
allocated (`--block-size=1`). `node_modules` does not exist: the projects
use the static template.

## Results

### 50 projects, one runtime version

| Item, per project | Apparent | Allocated |
|---|---|---|
| `tureen.lock` (metadata) | 227 B | 4,096 B |
| `.tureen/` (build staging, removed after a successful build) | 0 B | 0 B |
| Native artifacts in the project | 0 B | 0 B |
| `release/` (the packaged app: runtime, pack, notices; `tar.gz`) | 242,013 B | 245,760 B |

| Item | Value |
|---|---|
| Store after the first project | 547,710 B |
| Store after 50 projects | 550,111 B (+2,401 B: project registry entries) |
| `tureen build --offline`, 50 builds | min 81 ms, median 81 ms, max 90 ms |

The runtime exists once in the store. The release archive is the build
output the user ships, not a cache; it is listed for completeness.

### Projects on different runtime versions

| Projects | Versions | Store, apparent | Store, allocated | `.tureen` and lock, all projects |
|---|---|---|---|---|
| 1 | 1 | 547,711 B | 561,152 B | 229 B |
| 5 | 5 | 2,738,495 B | 2,789,376 B | 1,145 B |
| 10 | 10 | 5,476,985 B | 5,574,656 B | 2,290 B |
| 20 | 20 | 10,953,955 B | 11,145,216 B | 4,580 B |

The store grows by one runtime per version and is shared by every project
on that version. Synthetic versions do not share blobs; real releases that
keep a file unchanged would share it.

### After cleanup

| Step | Store, apparent |
|---|---|
| Before | 550,111 B |
| After deleting 25 projects and `tureen cache gc` | 548,886 B (0 artifacts removed: the other 25 projects still use the runtime; the registry entries of the deleted projects were pruned) |
| `tureen clean` in the other 25 projects | 5,675 B left in those projects (their `tureen.lock` files) |

## Acceptance

| Criterion ([RUNTIME_DISTRIBUTION](../../specs/core/RUNTIME_DISTRIBUTION.md#acceptance-criteria-phase-5)) | Result |
|---|---|
| 50 projects on one version add less than 1 MB of native artifacts per project | 0 B per project, 227 B of metadata; **VERIFIED** on this builder |

## Limits

- One filesystem without reflink; reflink filesystems were not measured.
- Synthetic versions for scaling; real release series were not measured.
- No measurement of other frameworks; no comparison is claimed.
