# Branding

Status: **Draft** (Phase 0). Availability checks are a snapshot from
2026-12-08 and are not legal clearance.

## Name

**Tureen** — a lidded serving vessel. The metaphor: a simple container that
holds and serves what is inside (the web app), without being the dish itself.

- Pronunciation: /tjʊˈriːn/ or /təˈriːn/ ("tuh-REEN").
- Written as **Tureen** in prose, `tureen` in code, CLI and package names.
- Do not write "TUREEN", "TureenJS" or "Tureen.js".

## Availability snapshot (2026-12-08)

| Namespace | Status |
|---|---|
| npm `tureen`, `create-tureen`, `@tureen/*` packages | Free (package 404s). Scope ownership not confirmed |
| crates.io, PyPI, Homebrew `tureen` | Free |
| GitHub `tureen` | Taken by an individual user account. The repository starts under the maintainer account (`github.com/Obed0101/tureen`); an organization (for example `tureen-dev`, free at snapshot) can be created later and the repository transferred |
| Domains | `tureen.dev`, `tureen.io`, `tureen.sh` showed no DNS records (registration not confirmed); `tureen.app` and `tureen.com` appear registered |
| Similar names | One small unrelated GNOME AI client repository named "tureen"; no app framework found |
| Trademarks | **Not searched.** USPTO/EUIPO/WIPO search in Nice classes 9 and 42 required before public launch |

Decisions pending: register the npm scope and the
primary domain (`tureen.dev` proposed) once the maintainers approve; see
[IMPLEMENTATION_PLAN](IMPLEMENTATION_PLAN.md#phase-0--research-and-specification).

## Tagline

Primary: **"Web apps, natively served."**

Alternatives under consideration:

- "Your web app, in a native vessel."
- "Ship the app, not the toolchain."

## Voice

- Precise and modest: state what is measured, link to the measurement.
- No comparisons without a benchmark link; no disparagement of other
  projects. Tureen builds on ideas from Tauri, Electron, Capacitor, Expo,
  Wails, Neutralinojs and others, and says so.
- Short sentences, active voice, plain English for an international audience.

## Logo (concept)

- A geometric tureen silhouette: a rounded bowl, a lid as a single arc, and a
  small knob — readable at 16 px.
- The lid arc doubles as a "connection" or "bridge" stroke between the
  container and its content.
- One-color mark first; works on light and dark backgrounds. No gradients
  required for recognition.
- Deliverables: SVG mark, wordmark, app icon templates per platform,
  favicon, social card. Files go in `assets/brand/` under CC BY 4.0 for the
  artwork, with trademark rights reserved.
- Files in [`assets/brand/`](../assets/brand/README.md): the mark, the
  favicon, Windows, macOS and Linux icons and the social preview, all
  built from one master image by `scripts/brand/build_icons.py`. A
  one-color variant and a vector source are not done.

## Palette (proposal)

| Role | Name | Hex | Notes |
|---|---|---|---|
| Primary | Glaze | `#2F6F62` | Deep teal-green, ceramic glaze |
| Accent | Ember | `#E07A3F` | Warm orange for highlights and the knob |
| Ink | Ink | `#1B1F23` | Text on light |
| Paper | Porcelain | `#F6F3EE` | Light background |
| Dark surface | Cast iron | `#121518` | Dark background |

Contrast must meet WCAG 2.2 AA for text; verify each pairing before use.

## Typography

- Docs and site: a system font stack for UI text; a monospace stack for code.
- No custom webfont required for the brand to work.

## Trademark policy (summary)

A full `TRADEMARKS.md` will be published before the first release, modeled on
common open source policies:

- Anyone may use the name to refer to the project truthfully ("built with
  Tureen", "plugin for Tureen").
- Forks and derived distributions must not use the name or logo in a way that
  suggests they are the official project.
- Names of third-party packages may use `tureen-plugin-*` or
  `@scope/tureen-*` patterns; the `@tureen/*` npm scope is reserved for
  official packages.
- Domain names and company names containing "tureen" require permission.
- The logo may be scaled but not modified.

Steward of the marks: the project maintainers until a fiscal host or
foundation is chosen ([GOVERNANCE](../GOVERNANCE.md)).
