# Linux hello comparison protocol

Use the [benchmark methodology](../../specs/BENCHMARK_METHODOLOGY.md).
Build the same static web directory and one 800 × 600 window for each host.
Compare the minimal Tureen release host with the regular Tauri release and
with a separate Tauri release using size optimization, LTO, stripping, abort
on panic, one codegen unit and a shared Cargo target directory.

Record the distribution file, installed tree and executable separately;
do not call the Tureen tarball an installer. Use page-reported first
contentful paint relative to process launch, not the load event. The second
launch in each pair is warm. Do not flush the whole shared VM's caches;
without a reset, label first-launch times uncontrolled, not cold. Sample
the entire descendant tree ten seconds after load. An unreadable helper is
a missing memory sample, not zero bytes.

Exclude one warm-up before 30 timing samples. Report n, median, nearest-rank
p95, minimum and maximum. Use 10,000 percentile bootstrap resamples of the
difference of medians (Tureen minus competitor, seed 10). Report missing
samples and do not award passes from incomplete comparisons. Product gates:
Tureen package and idle PSS at most 1.10 times the comparator; ten-project
development storage at most 0.20 times each Tauri configuration. No
superiority threshold for startup or build time; those are descriptive.

Separate project directories from global tools/caches, and count shared
files once. The ten-project same-version case is not the different-minor
scaling experiment. Measure the time of the packaging command, excluding
host toolchain installation, and distinguish fresh output with installed
dependencies from a build following a one-file frontend edit.

Keep the original distribution-size row (tar.gz versus deb) visible.
For a matched installer row, also package the unchanged Tureen project as
a deb outside the measured project trees; compare deb to deb at the same
1.10 limit. Earlier runs without that observation have no Tureen deb size.
Do not substitute the archive or an installer from a different workload.
`COMPARE_FOOTPRINT_ONLY=1` measures packages and ten independently
created and built projects per profile without the edit or launch series.
Measure actual output trees, not an extrapolation from fewer projects.
Use a fresh result directory; do not merge files from separate runs.

In the JSON summary, `medianRatio` is Tureen divided by the named Tauri
profile. `maxRatio: null` means there is no registered threshold.
Sizes and the first project's first build are single observations;
the first builds of later projects are not repetitions. `missing` counts
absent observations per metric and profile; a partial series can have a
descriptive median but cannot pass a gate or yield a reported interval.
