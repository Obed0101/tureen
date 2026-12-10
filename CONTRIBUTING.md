# Contributing to Tureen

Thanks for your interest in Tureen. The project is **pre-release**: the
runtime, CLI and SDK exist and are verified on Linux, but there is no signed
release, and Windows, macOS, Android and iOS have not been run on real
hardware ([status](runtime/RESULTS.md)). The most valuable contributions
right now are test runs on hardware the project does not have, bug reports,
reviews of the specifications and evidence that confirms or refutes a
claim.

- Read [README.md](README.md) and [ARCHITECTURE.md](ARCHITECTURE.md) first.
- Specifications live in [specs/](specs/). Decisions live in
  [specs/decisions/](specs/decisions/).
- Be kind. The [Code of Conduct](CODE_OF_CONDUCT.md) applies everywhere.

## Ways to contribute

| You want to | Do this |
|---|---|
| Ask a question or discuss an idea | Start a GitHub Discussion |
| Report a bug or a spec error | Open an issue with the matching template |
| Test on a platform or device | Pick a task in [`.github/help-wanted/`](.github/help-wanted/) and report with the **Platform test result** issue form |
| Report a vulnerability | Follow [SECURITY.md](SECURITY.md); never a public issue |
| Propose a feature or design change | Open an issue labeled `rfc`; large changes need an ADR |
| Fix a typo or small doc issue | Open a pull request directly |
| Find a first code task | Look for issues labeled `good first issue` |
| Add a benchmark or measurement | Follow [specs/BENCHMARK_METHODOLOGY.md](specs/BENCHMARK_METHODOLOGY.md) |

## Developer Certificate of Origin

Tureen uses the [Developer Certificate of Origin](https://developercertificate.org/)
instead of a CLA. Sign off every commit:

```sh
git commit -s -m "fix(ipc): validate frame length before allocation"
```

By signing off you certify that you wrote the change or have the right to
submit it under the project's license.

## License of contributions

Unless you explicitly state otherwise, any contribution intentionally submitted
for inclusion in Tureen shall be dual licensed under the
[MIT License](LICENSE-MIT) and the [Apache License, Version 2.0](LICENSE-APACHE),
without any additional terms or conditions.

## Pull request rules

1. One logical change per pull request.
2. Link the issue or ADR it implements.
3. Include tests for behavior changes. Security-relevant code (IPC parsing,
   permission checks, path handling, pairing) also needs fuzz or negative
   tests.
4. Update documentation and specs in the same pull request.
5. Add an entry under `Unreleased` in [CHANGELOG.md](CHANGELOG.md) for
   user-visible changes.
6. Do not add a dependency without explaining in the pull request why it is
   needed, its license, its size cost, and why existing code cannot do the job.
   New dependencies in the production runtime require an ADR.
7. CI must pass. Maintainers may ask for benchmark evidence for changes on hot
   paths.

## Commit messages

[Conventional Commits](https://www.conventionalcommits.org/) with a scope:

```text
<type>(<scope>): <imperative summary, max 72 chars>

<body: what and why, wrapped at 72 columns>

Signed-off-by: Name <email>
```

Types: `feat`, `fix`, `perf`, `refactor`, `docs`, `test`, `build`, `ci`,
`chore`, `spec`.
Scopes: `runtime`, `ipc`, `platform-macos`, `platform-windows`,
`platform-linux`, `cli`, `sdk`, `plugin-<name>`, `devtools`, `mcp`, `bench`,
`specs`, `docs`.

All code, comments, documentation, file names and commit messages are written
in **English**.

## Evidence and status

Specs, results and pull requests mark claims as **VERIFIED** (a recorded
run with linked output), **REPORTED** (stated by someone, not reproduced
here) or **UNVERIFIED** (not run). They distinguish **impossible**,
**hard**, **not implemented** and **no evidence**. A result names the
commit, the machine (OS, hardware or VM, WebView and toolchain versions)
and links its raw output under `runtime/results/` or `benchmarks/results/`.
Do not claim that Tureen is faster, smaller or safer than another project
without a report produced under the
[benchmark methodology](specs/BENCHMARK_METHODOLOGY.md).

When you report a test run, remove user names, host names, local paths, IP
addresses, serial numbers, device and signing identifiers, and tokens.

## AI-assisted contributions

Coding agents and AI tools are welcome. Read [AGENTS.md](AGENTS.md) and
disclose substantial AI assistance in the pull request description. The
person who submits the pull request is responsible for its content and
for the DCO sign-off.

## Coding standards

These standards apply to all code in the repository. The runtime is written in
hardened C++ with C ABI boundaries
([ADR 0004](specs/decisions/0004-runtime-language.md)); plugins may use any
language that exports the C ABI
([PLUGIN_SYSTEM](specs/core/PLUGIN_SYSTEM.md)).

### General

- Prefer simple, explicit code over clever code. Optimize only with
  measurements.
- No global mutable state outside clearly documented runtime singletons.
- Every allocation in the runtime has an owner and a documented lifetime.
- Errors are values: never abort the process on input from the WebView, the
  network or a file.
- Public APIs are documented at the declaration site and covered by tests.
- No personal names, private paths, credentials or real user data in code,
  examples, fixtures or tests.

### Naming

| Item | C++ | C / C ABI | TypeScript |
|---|---|---|---|
| Files | `snake_case.cpp/.hpp` | `snake_case.c/.h` | `kebab-case.ts` |
| Types | `PascalCase` | `tureen_name_t` | `PascalCase` |
| Functions | `snake_case` | `tureen_module_verb` | `camelCase` |
| Constants | `k_snake_case` | `TUREEN_UPPER_CASE` | `UPPER_CASE` or `camelCase` |
| Namespaces or packages | `tureen::<module>` | — | `@tureen/<name>` |

C++, C and Objective-C++ code is formatted with the repository
`clang-format` configuration. TypeScript is formatted by the repository
formatter and must compile with `strict: true`. Platform shims in
Objective-C++ are kept as small as possible.

### Error handling

- C++: errors are returned as values (a status or result type); no
  exceptions cross a module or C ABI boundary; RAII for cleanup.
- C ABI: functions return `tureen_status_t`; outputs go through pointers;
  error details are retrievable with `tureen_last_error()` scoped to the call.
- TypeScript: promises reject with `TureenError` carrying a stable `code`
  string; never reject with bare strings.
- IPC: every error crossing the bridge has a stable code from the error
  registry in [specs/core/API_DESIGN.md](specs/core/API_DESIGN.md).

### Memory safety rules (native code)

- Every build, including release, uses the hardening flags from
  [SECURITY_MODEL](specs/security/SECURITY_MODEL.md#memory-safety); CI also
  builds and tests with ASan and UBSan.
- Lengths, offsets and allocation sizes from external input use checked
  arithmetic helpers (unsigned wraparound is not trapped by the compiler).
- No raw `memcpy` into fixed-size buffers: use the bounds-checked copy
  helpers (Windows has no `_FORTIFY_SOURCE`).
- Prefer standard containers and `std::string_view` over raw
  pointer and length pairs inside C++ code.
- Parsing code for IPC, configuration and pairing must be fuzzed.
- Ownership crossing the C ABI is explicit: the allocating side frees.
- No raw pointer from the WebView or a plugin is trusted; lengths are checked
  before use.

## Tests

- Runtime and CLI unit and property tests live in `runtime/tests/`; fuzz
  targets in `runtime/fuzz/`. `ctest --test-dir build` runs the unit tests
  ([build](runtime/README.md#build)).
- `runtime/ci/linux.sh` runs everything CI runs: builds, sanitizers, fuzz
  smoke runs, the reference apps and the distribution checks. It installs
  packages, so run it on a disposable machine or container.
- WebView test suites for apps: [testing guide](docs/guides/testing.md).
- Platform tests run on real hosts in CI for each supported platform. A
  platform is not "supported" until it has CI coverage on real hardware or
  official VMs.

## Review checklist

Reviewers check: correctness, tests, security impact, binary-size impact,
documentation, changelog, license of new code, and that no personal or private
data is included.
