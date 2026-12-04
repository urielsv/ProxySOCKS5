# Report and delivery

Tracking issue: TBD

## Problem

A **delivery** is graded only if the material is complete (BR-007): a report with the eleven sections of BR-002 in order, the sources and build files (BR-003), a root README that says where everything is and how to build and run it (BR-004), all inside a tarball that is a full-history clone of the repository (BR-005). None of that exists yet. There is no `docs/report/`, no toolchain to render it, no diagrams, the README still says *(pending)*, and nothing produces or checks the tarball. ADR-0014 asks for a committed PDF that CI proves fresh, and ADR-0013 asks for a `make dist` that refuses to ship a broken or incomplete clone. Without them, five people editing ADRs, the RFC and the README will let the report drift silently, and the hand-in will be assembled by hand the night of the deadline.

## Requirements covered

- BR-002: report with the eleven mandated sections, in order, as PDF.
- BR-003: sources and build files in the delivery (checked by `make dist`).
- BR-004: root README with material locations, build procedure, artifact locations, how to run each artifact and its options.
- BR-005: delivery tarball is a full-history clone that contains every material, including the PDF.
- BR-006: the team's own demo cases are written down (report §7) and replayable.
- BR-007: completeness checked before anything is published.
- BR-008: the release checklist puts the Campus ITBA upload before the deadline.
- BR-010: README and report take the option set from the programs' `-h` output, so the pending arguments document changes one place.
- BR-023: the release checklist verifies staff answers are recorded.
- BR-024: manual GitHub Release with tarball, SHA-256, Linux and macOS binaries and the report PDF.
- NFR-004: the report answers maximum simultaneous **sessions** and throughput degradation.
- NFR-005: stress results are embedded from `docs/report/stress/`, with their run directories cited.
- NFR-018: CI checks report freshness on every PR and runs `make dist` (job owned by 0001/T8).
- NFR-023: prebuilt binaries for Linux x86_64 (reference) and macOS.
- C-002, C-003, C-006, C-007: `make` targets; report and diagram tools are development-only and never linked; everything in English; course material untouched.
- ADR-0013, ADR-0014, ADR-0016, ADR-0017, ADR-0021: the decisions this spec implements or depicts.

## Behaviour

### Report sources and structure (BR-002, ADR-0014)

1. THE report sources MUST be exactly eleven Markdown files `docs/report/NN-<slug>.md`, `NN` from `01` to `11`, plus `docs/report/metadata.yaml`; file `NN` MUST open with the level-1 heading `# NN. <title>` where `<title>` is the BR-002 title of section `NN` (BR-002).
2. WHEN the report builds THE build MUST concatenate the section files in `NN` order and MUST fail, naming the file, if a section file is missing, extra, out of order, or opens with a different heading (BR-002).
3. THE rendered PDF MUST start with a title page carrying the course, term, group number and every member's name and student ID from `metadata.yaml`, followed by section 1, which MUST be the table of contents listing sections 2–11 and their second-level headings with page numbers; WHEN `metadata.yaml` lists no member or a member without an ID THE build MUST fail (BR-001, BR-002).
4. THE report MUST be written in English (C-006, ADR-0014, staff question 4).

### Reuse without duplication (ADR-0014)

5. WHEN a section contains a fenced block with class `include` THE build MUST replace it with the parsed content of the repository file it names, shifting that file's headings so its top heading sits one level below the enclosing heading, or by the `shift` attribute when given.
6. WHEN an `include` block has `section="<heading text>"` THE build MUST include only the blocks under the first heading with exactly that text, up to the next heading of the same or higher level, without the heading itself; WHEN no heading matches, or two headings match, THE build MUST fail naming the file and the text.
7. WHEN an `include` block has `drop-title=true` THE build MUST drop the included file's first level-1 heading; WHEN it has `as=<lang>` THE build MUST include the file verbatim as a code block in that language.
8. WHEN an `include` path is absolute, leaves the repository root, does not exist, or names a file that itself contains an `include` block THE build MUST fail naming the path.
9. WHEN included or section content links to another repository file THE PDF MUST show the link text followed by the repository-relative path in monospace (only the path when the text already is the path), resolved from the directory of the file that holds the link; `http` and `https` links MUST stay hyperlinks.
10. THE report MUST take these contents from their single source by `include`, never by copy: the S5MP/1 definition (`docs/rfc/s5mp-v1.md`), the possible extensions (`docs/extensions.md`), the ADR index (`docs/adr/README.md`), the README sections "Building", "Build artifacts" and "Running", the settings table (S5MP §6), the stress results summary (`docs/report/stress/results.md`), and the captured examples under `docs/report/examples/` (BR-002, BR-004, NFR-004, NFR-005).
11. WHEN a section references an image THE build MUST fail if the file is missing or is not a PNG; diagrams MUST come from `docs/diagrams/export/` and stress charts from `docs/report/stress/` (NFR-004).

### Toolchain and rendering (ADR-0014)

12. WHEN `make report` runs THE build MUST render `docs/report/report.pdf` with pandoc and the Typst PDF engine, using `tools/report/template.typ`, the filter in `tools/report/`, and only the fonts embedded in Typst.
13. THE pandoc and Typst versions MUST be pinned in `tools/report/toolchain.env`, together with the SHA-256 of each platform's release archive and the digest of the matching `pandoc/typst` container image.
14. WHEN `tools/report/install-toolchain.sh` runs on Linux (x86_64, aarch64) or macOS (arm64, x86_64) THE script MUST download the pinned pandoc and Typst release archives, verify each against its pinned SHA-256, and install them under a per-user directory without root; WHEN a checksum differs THE script MUST install nothing and exit non-zero.
15. THE report build MUST support three runners: `pinned` (binaries from criterion 14, the default when installed), `docker` (the pinned image, the default otherwise when `docker` is available) and `path` (whatever is on `PATH`); WHEN the `path` runner's versions differ from the pinned ones THE build MUST warn and record the versions; WHEN no runner is usable THE build MUST fail with the install commands for the host.
16. WHEN the report is built twice from the same sources with the same pinned versions THE two PDFs MUST be byte-identical; the PDF creation date MUST come from the `date` field of `metadata.yaml`.
17. WHEN the rendered PDF exceeds 10 MiB THE build MUST fail; above 5 MiB it MUST warn.

### Freshness (ADR-0014, NFR-018)

18. WHEN `make report` succeeds THE build MUST write `docs/report/report.stamp` listing the SHA-256 of the PDF and of every input: the section files, `metadata.yaml`, the template, the filter, `toolchain.env`, and every file the filter included or embedded; the stamp MUST also record the runner and the pandoc and Typst versions.
19. WHEN `tools/report/check.sh` runs THE check MUST exit 0 only if every hash in `report.stamp` matches the working tree and every `docs/report/NN-*.md` is listed; otherwise it MUST exit 1 and print one line per stale file with its path and `changed`, `missing` or `unlisted`. THE check MUST NOT need pandoc, Typst, Docker or network.
20. THE freshness verdict MUST NOT depend on file modification times (git checkout does not preserve them).
21. WHEN a PR is opened or updated CI MUST run the report and diagram freshness checks in a job named `report-fresh` that fails on a stale report or stale diagram exports, and MUST run the report tool tests with the pinned toolchain installed by criterion 14 in a job named `report-tools` (NFR-018).

### Diagrams (ADR-0014)

22. THE repository MUST hold, for each diagram listed in the design, a `diagram-design` source `docs/diagrams/<slug>.html` and its exports `docs/diagrams/export/<slug>.svg` (system fonts, no network request) and `docs/diagrams/export/<slug>.png` (scale 2).
23. WHEN `make diagrams` runs THE build MUST, for every `docs/diagrams/*.html`, run the skill's `self_check.py` and `verify_geometry.py`, fail on any finding, then export the SVG and PNG with the skill's export scripts and write `docs/diagrams/export/exports.stamp` with the hash of each source and export.
24. WHEN Playwright or its browser is missing THE diagram export MUST fail with a message saying what to install, and MUST NOT install anything itself.
25. WHEN a diagram source changes without re-export, or an export is missing or has no source, THE diagram freshness check MUST fail naming the slug (criterion 21).
26. EVERY exported diagram MUST be embedded in at least one report section, with a caption and alt text taken from the diagram's `<title>`.

### README (BR-004)

27. THE root README MUST have the sections "Materials", "Building", "Build artifacts", "Running" and "Delivery", and MUST contain no *(pending)* marker (BR-004).
28. THE "Materials" table MUST list the location of the report PDF and sources, source code, build files, requirements, ADRs, specs, the RFC, diagrams, stress results, tools and course material; WHEN a path or relative link in the README does not exist in the tree THE README check MUST fail naming it (BR-004, BR-005).
29. "Building" MUST give the commands to install the prerequisites on Ubuntu and macOS and to build each profile; "Build artifacts" MUST say what `bin/`, `build/<profile>/`, `dist/` and `docs/report/report.pdf` contain (BR-004).
30. "Running" MUST hold, for `socks5d` and `socks5ctl`, a usage block between `<!-- usage: <program> -->` and `<!-- /usage -->`; WHEN the README check runs after `make` THE check MUST fail unless each block equals the output of `bin/<program> -h` exactly and `-h` exits 0 (BR-004, BR-010, NFR-020).

### `make dist` (ADR-0013, BR-005)

31. WHEN `make dist` runs with modified, staged or untracked non-ignored files THE script MUST refuse, list them, and create nothing under `dist/`.
32. WHEN the repository is a shallow clone THE script MUST refuse with the command that unshallows it.
33. THE script MUST create the delivery clone from the repository with the full history of `HEAD`, on the current branch name (detached when `HEAD` is detached), with the exact tag at `HEAD` if there is one, with `origin` set to `DIST_ORIGIN_URL` (default `https://github.com/urielsv/ProxySOCKS5.git`), and with no other branches, remotes or `FETCH_HEAD`; THE clone's commit count and `HEAD` commit MUST equal the source's (BR-005).
34. THE script MUST pack the clone, before any build, into `dist/<name>.tar.gz` with top-level directory `<name>/`, where `<name>` is `ProxySOCKS5-<git describe --tags --always>`; WHEN running on macOS THE tarball MUST NOT contain AppleDouble (`._*`) entries.
35. THE script MUST extract that tarball into a fresh directory and, there, with `PROFILE`, compiler and make flags from the caller's environment removed: run the report freshness and diagram checks, run `make` and `make test`, run the README check (criterion 30), and verify that the build left `git status --porcelain` empty; WHEN any step fails THE script MUST exit non-zero and leave no new file under `dist/` (BR-003, BR-007).
36. THE script MUST verify the tarball contains `README.md`, `Makefile`, `src/`, `docs/report/report.pdf` and `.git/` (BR-002–BR-005).
37. WHEN every step passes THE script MUST write `dist/<name>.tar.gz.sha256` in the `sha256sum` format with the bare file name, so `sha256sum -c` (Linux) and `shasum -a 256 -c` (macOS) verify it from inside `dist/`, and MUST print the tarball path, size, commit and SHA-256 (BR-024).
38. WHEN every step passes THE script MUST also write `dist/<name>-<os>-<arch>.tar.gz` holding `socks5d`, `socks5ctl` (release profile, built in the extracted copy), `README.md` and `LICENSE`, with its own `.sha256` (BR-024, NFR-023).
39. THE script MUST remove its working directories on every exit path, including interruption.

### Release (BR-024)

40. `tools/dist/README.md` MUST contain a release checklist covering, in order: readiness (D1 tickets closed, CI green on `main`, staff answers recorded per BR-023, report rebuilt and reviewed, stress results committed), an annotated tag on the `main` commit, `make dist` on Linux x86_64 for the source tarball and Linux binaries, `make dist` on macOS for macOS binaries only, checksum verification, the Campus ITBA upload before the deadline (BR-008), the GitHub Release with tarball, checksums, binaries and report PDF, and a download-and-verify of the published assets (BR-005, BR-006, BR-024).
41. THE checklist MUST state that the tarball uploaded to Campus ITBA and the one attached to the Release are the same file, verified by SHA-256.

## Edge cases

| Case | Covered by |
|---|---|
| Section file renamed, added, deleted or retitled | 1, 2, 19 (`unlisted`/`missing`); `build_test.sh` |
| Included file renamed or deleted | 8, 19; `include_test` fixtures |
| Included heading text changed or duplicated | 6; `include_test` |
| Include path `../../etc/passwd` or `/etc/passwd` | 8; `include_test` |
| Nested include | 8; `include_test` |
| Relative link inside an included ADR (`0003-poll-based-selector.md`) | 9; `include_test` |
| `docs/extensions.md` has a blank line splitting its table | 10; fixed in T7 so the table renders whole |
| SVG or missing image referenced from a section | 11; `include_test` |
| Box-drawing characters in ADR ASCII diagrams | 12 (DejaVu Sans Mono is embedded in Typst); visual check in T1 |
| Contributor has a different pandoc or Typst on `PATH` | 15, 18 (versions in the stamp) |
| Checkout sets every mtime to "now" | 20; hash-based stamp |
| Whitespace-only edit to an included file | 19 reports it stale; rebuilding is one command |
| Two PRs rebuild the PDF and conflict | `.gitattributes` marks it binary; resolve by rebuilding after rebase (design) |
| PDF grows the history | 17; squash merges keep one PDF per PR on `main` |
| Diagram edited, exports not refreshed | 25 |
| Playwright missing | 24 |
| Offline while exporting | 22 (SVG makes no request); PNG export documented as needing network for web fonts |
| `-h` output changes when BR-010 is answered | 30 forces the README update; report includes README, so 19 forces the PDF |
| `make dist` with a stray untracked file | 31 |
| `make dist` with only ignored files (`build/`, `bin/`) present | 31 allows it; 33 never ships them |
| CI checkout with `fetch-depth: 1` | 32 |
| CI detached `HEAD` on a PR merge commit | 33 |
| Personal WIP branches in the local clone | 33 (only `HEAD`'s history) |
| `origin` pointing at a local path | 33 |
| `PROFILE=asan` exported in the caller's shell | 35 |
| Build writes a tracked file or an output `.gitignore` misses | 35 (`git status --porcelain`) |
| `check` not installed on the machine running `make dist` | 35 fails at `make test`; checklist lists prerequisites |
| `sha256sum` absent (macOS) | 37 (`shasum -a 256` fallback) |
| macOS `tar` adds `._*` files | 34 |
| Ctrl-C during `make dist` | 39 |
| Tag already exists, or `HEAD` not on `main` at release | 40 |
| Campus upload and Release asset differ | 41 |
| Late upload | 40 (BR-008 reminder) |

## Out of scope

- Writing the stress results and charts: 0006 produces `docs/report/stress/<run-id>/`, `results.md` and the chart PNGs; this spec embeds them.
- The CI `dist` job: 0001/T8 runs `make dist`; this spec provides the script and the `report-fresh` job.
- A tag-triggered release pipeline (ADR-0013).
- A `text/plain` report (ADR-0014).
- A Spanish report, unless staff question 4 says so; that would be a new ADR.
- D2 content (dissectors): the report describes only the D1 seam (BR-011, ADR-0022).
