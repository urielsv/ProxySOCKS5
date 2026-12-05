# Report and delivery: design

## Modules touched

No C module changes. The seams are files and scripts, each with one job:

| Path | Job | New |
|---|---|---|
| `docs/report/NN-<slug>.md`, `metadata.yaml` | Report sources, one file per BR-002 section | yes |
| `docs/report/report.pdf`, `report.stamp` | Committed output and its freshness stamp | yes |
| `docs/report/examples/*.txt` | Captured transcripts the report includes | yes |
| `tools/report/build.sh` | Section lint, runner selection, pandoc call, stamp write | yes |
| `tools/report/check.sh` | Report freshness, no rendering tools needed | yes |
| `tools/report/include.lua` | Pandoc filter: includes, link rewriting, image rules, dependency list | yes |
| `tools/report/template.typ` | Typst template: title page, page style, fonts | yes |
| `tools/report/toolchain.env` | Pinned versions, archive checksums, image digest | yes |
| `tools/report/install-toolchain.sh` | Per-user install of the pinned pandoc and Typst | yes |
| `tools/report/capture-examples.sh` | Replays the demo cases and writes `docs/report/examples/` | yes |
| `tools/lib/stamp.sh` | Write and check hash stamps (report and diagrams) | yes |
| `tools/lib/sha256.sh` | `sha256sum` or `shasum -a 256`, whichever exists | yes |
| `docs/diagrams/<slug>.html`, `export/` | Diagram sources and exports | yes |
| `tools/diagrams/export.sh` | Checks and exports every diagram, writes its stamp | yes |
| `.diagram-design` | Project marker `profile: default`, so every member gets the same style without the onboarding gate | yes |
| `tools/dist/dist.sh`, `tools/dist/README.md` | `make dist`; how it works and the release checklist | yes |
| `tools/dist/check-readme.sh` | BR-004 checks on the README | yes |
| `Makefile` | Targets `report`, `diagrams`, `dist` (0001 design reserves `dist` for this spec) | change |
| `.github/workflows/ci.yml` | Job `report-fresh` | change |
| `.github/workflows/tooling.yml` | Runs the shell tests below | change |
| `.gitattributes` | `*.pdf binary`, `*.png binary`, `docs/** text eol=lf` | yes |
| `README.md` | Completed per BR-004 | change |
| ADR-0023 | Target table gains `report` and `diagrams` | change |

All scripts are POSIX `sh` (`set -eu`), run from any directory (they `cd "$(git rev-parse --show-toplevel)"`), and take no secrets. None of this is built into or linked with `socks5d` or `socks5ctl` (C-003); the toolchain is development-only and falls under staff question 2.

### `tools/lib/sha256.sh` and `tools/lib/stamp.sh`

Shared by the report and the diagrams, the two real uses.

```sh
. tools/lib/sha256.sh
sha256_file FILE            # prints the lowercase hex digest; exit 2 if no tool
```

```sh
sh tools/lib/stamp.sh write STAMP [--meta KEY=VALUE]... --out FILE... --in FILE...
sh tools/lib/stamp.sh check STAMP [--expect GLOB]...
```

Stamp format, one record per line, sorted by path with `LC_ALL=C`, paths repository-relative:

```text
# Written by tools/report/build.sh; checked by tools/report/check.sh. Do not edit.
meta runner pinned
meta pandoc 3.x.y
meta typst 0.x.y
out 9f2c…  docs/report/report.pdf
in  1ab4…  docs/adr/README.md
in  77e0…  docs/report/01-contents.md
```

`check` recomputes every `out` and `in` hash and expands each `--expect` glob; every match must appear as an `in` or `out` record. Exit 0 fresh; 1 stale, with one `stale: <path> (changed|missing|unlisted)` line each; 2 malformed stamp or usage. Paths with whitespace are refused at `write` (exit 2), so the format never needs quoting. Content hashes, not mtimes, because `git checkout` sets every mtime to the checkout time (criterion 20).

### Report sources

| File | BR-002 title | Own prose | Included from its single source |
|---|---|---|---|
| `01-contents.md` | Table of contents | none | raw Typst `#outline(title: none, depth: 2)` |
| `02-protocols.md` | Detailed description of the protocols and applications | SOCKS5 as implemented: `CONNECT` only (ADR-0005), methods `00`/`02`, ATYPs, reply mapping (FR-007), sequential attempts (ADR-0018), loopback deny (ADR-0019); what `socks5d` and `socks5ctl` do | `docs/rfc/s5mp-v1.md` (`drop-title`); diagrams `connect-request-sequence`, `session-state-machine`, `mgmt-session-lifecycle`, `s5mp-message-examples` |
| `03-problems.md` | Problems found during design and implementation | Each problem, what we tried, what we chose, with its ADR: course-material defects (research #1), partial writes, resolver blocking, lingering close, half-close, deadlines | diagram `event-loop` |
| `04-limitations.md` | Limitations | `poll()` scale, measured maximum sessions (from `results.md`), volatile state (ADR-0009), plaintext management (ADR-0006), one salted SHA-256 without key stretching (ADR-0007), numeric-only client addresses (ADR-0020), BR-010 baseline options | none |
| `05-extensions.md` | Possible extensions | one paragraph | `docs/extensions.md` (`drop-title`) |
| `06-conclusions.md` | Conclusions | prose | none |
| `07-test-examples.md` | Test examples | test strategy: unit seams, conformance, e2e, sanitizers, stress method (NFR-025); the team's demo cases (BR-006); the Chromium `NMETHODS` note from 0003 | `tools/conformance/README.md` section "Coverage"; `docs/report/stress/results.md`; chart PNGs from `docs/report/stress/`; `docs/report/examples/curl-*.txt` (`as=text`); diagram `lab-deployment` |
| `08-installation.md` | Detailed installation guide | supported platforms (ADR-0011), verifying the build with `make test`, optional lab | README sections "Building" and "Build artifacts" |
| `09-configuration.md` | Configuration instructions | users and roles at startup (ADR-0007, ADR-0008), defaults, what is volatile | README section "Running"; `docs/rfc/s5mp-v1.md` section "6. Settings" |
| `10-configuration-examples.md` | Configuration and monitoring examples | one sentence per example | `docs/report/examples/socks5ctl-*.txt` (`as=text`) |
| `11-design.md` | Design document (architecture) | layers and modules (ADR-0017), event loop and threads (ADR-0003, ADR-0004, ADR-0010), session state machine (ADR-0021), management side (ADR-0020), dissector seam (ADR-0022, BR-011), build and test layout (ADR-0023) | `docs/adr/README.md` (`drop-title`); diagrams `architecture-layers`, `event-loop`, `session-state-machine` |

Section titles appear in the heading as `# NN. <title>`; Typst heading numbering is off so the numbers are BR-002's, and section 1 is the outline. `build.sh` holds the eleven expected headings as data and checks them before calling pandoc (criteria 1, 2).

`metadata.yaml`:

```yaml
title: "ProxySOCKS5"
subtitle: "SOCKSv5 proxy, management protocol and client"
course: "Protocolos de Comunicación, ITBA"
term: "2026/2"
group: <number>
delivery: "First delivery"
date: "YYYY-MM-DD"
members:
  - name: "<full name>"
    id: "<student id>"
lang: en
papersize: a4
```

### `tools/report/include.lua`

One pandoc Lua filter, three passes in one `Pandoc` function so it can track the enclosing heading level:

1. **Includes.** For each `CodeBlock` with class `include`, the body is one repository-relative path. Validation: not absolute, no component `..`, file exists, file has no line starting with a fence followed by `{.include` (criterion 8). Markdown is read with `pandoc.read(text, "markdown")`. `drop-title=true` removes the first level-1 `Header`; `section="T"` keeps the blocks after the unique `Header` whose `pandoc.utils.stringify` equals `T`, up to the next header with level ≤ its level (criterion 6). Headings shift by `shift`, or by `enclosing_level - top_level + 1` (criterion 5). `as=<lang>` yields `pandoc.CodeBlock(text, {class = lang})` (criterion 7). Each included path goes to the dependency list.
2. **Links.** A `Link` whose target has no URI scheme is resolved against the directory of the file that holds it (the section file or the included file, tracked per block), normalised to a repository path, and replaced by its content plus ` (`<path>`)` as `Code`, or by the `Code` alone when the text equals the path (criterion 9). Fragments are dropped from the shown path. Missing targets fail the build, which catches dead links in ADRs early.
3. **Images.** An `Image` path is resolved the same way; it must exist and end in `.png` (criterion 11). Its path goes to the dependency list.

At the end the filter writes the sorted, de-duplicated dependency list to the file named by the environment variable `REPORT_DEPS`. Errors use `error("include.lua: <file>: <reason>")`, which makes pandoc exit non-zero.

### `tools/report/template.typ`

Adapted from pandoc's default Typst template (`pandoc -D typst`, dual-licensed GPL-2.0-or-later / BSD-3-Clause), with a header naming that origin. It adds the title page from `metadata.yaml` (course, term, group, delivery, members table, date), A4 pages with page numbers, Libertinus Serif 11 pt for text and DejaVu Sans Mono for code (both embedded in Typst), heading numbering off, figures with captions, and tables that break across pages. `build.sh` fails before rendering when `members` is empty or a member has no `id` (criterion 3).

### `tools/report/toolchain.env` and `install-toolchain.sh`

```sh
PANDOC_VERSION=3.x.y
TYPST_VERSION=0.x.y          # the pair shipped in the pinned image
REPORT_IMAGE=pandoc/typst:3.x.y@sha256:<digest>
PANDOC_SHA256_linux_x86_64=<hex>    PANDOC_ASSET_linux_x86_64=pandoc-<v>-linux-amd64.tar.gz
PANDOC_SHA256_linux_aarch64=<hex>   PANDOC_ASSET_linux_aarch64=pandoc-<v>-linux-arm64.tar.gz
PANDOC_SHA256_darwin_arm64=<hex>    PANDOC_ASSET_darwin_arm64=pandoc-<v>-arm64-macOS.zip
PANDOC_SHA256_darwin_x86_64=<hex>   PANDOC_ASSET_darwin_x86_64=pandoc-<v>-x86_64-macOS.zip
TYPST_SHA256_<os>_<arch>=<hex>      TYPST_ASSET_<os>_<arch>=typst-<target>.tar.xz
```

T1 fills the values by taking the pandoc and Typst versions bundled in the newest `pandoc/typst` image at implementation time and recording that image's digest, so both runners render with the same pair.

`install-toolchain.sh` maps `uname -s`/`uname -m` to `<os>_<arch>`, downloads both assets from their GitHub release URLs with `curl -fsSL` into a temporary directory, checks them with `sha256_file`, and only then unpacks into `${XDG_DATA_HOME:-$HOME/.local/share}/proxysocks5/report-toolchain/pandoc-<v>-typst-<v>/bin/`. It is idempotent and needs no root. Install instructions in `tools/report/README.md`:

| Host | Recommended | Alternative |
|---|---|---|
| Ubuntu / Debian | `sh tools/report/install-toolchain.sh` (needs `curl`, `xz-utils`, `unzip`) | Docker runner |
| macOS | `sh tools/report/install-toolchain.sh` | `brew install pandoc typst` with `REPORT_RUNNER=path` (versions recorded, warning if not pinned) |

### `tools/report/build.sh` (`make report`)

1. Source `toolchain.env`; pick the runner from `REPORT_RUNNER` or the default order `pinned`, `docker`, else fail with the host's install commands (criterion 15).
2. Lint section files and `metadata.yaml` (criteria 1–3).
3. Derive `SOURCE_DATE_EPOCH` from `date` (00:00 UTC, computed in `awk` so it works with GNU and BSD `date`) (criterion 16).
4. Render into a temporary file:

```sh
pandoc --from=markdown+raw_attribute --metadata-file=docs/report/metadata.yaml \
  --template=tools/report/template.typ --lua-filter=tools/report/include.lua \
  --resource-path=docs/report --pdf-engine=typst \
  --pdf-engine-opt=--ignore-system-fonts \
  -o "$tmp/report.pdf" docs/report/[0-9][0-9]-*.md
```

   The `docker` runner runs the same command in `$REPORT_IMAGE` with the repository mounted read-only at `/data`, the output directory mounted writable, `--user "$(id -u):$(id -g)"` and `--network none`.
5. Check size (criterion 17), move the PDF into place, then call `stamp.sh write docs/report/report.stamp --meta runner=… --meta pandoc=… --meta typst=… --out docs/report/report.pdf --in <fixed inputs> <REPORT_DEPS>` (criterion 18).

The PDF is replaced only after a successful render, so a failed build leaves the committed PDF and stamp untouched.

`check.sh` is `stamp.sh check docs/report/report.stamp --expect 'docs/report/[0-9][0-9]-*.md' --expect docs/report/metadata.yaml --expect 'tools/report/*.lua' --expect tools/report/template.typ --expect tools/report/toolchain.env` (criterion 19).

### `tools/report/capture-examples.sh`

Builds nothing; it needs `bin/socks5d`, `bin/socks5ctl`, `curl` and `python3`. It starts `socks5d` on the default ports with one demo `user` and one `admin` (passwords are fixed demo values printed in the report, never real ones), a `python3 -m http.server` on loopback, and runs `socks5ctl SET allow-loopback on`. It then replays the demo cases, writing each command line (prefixed `$ `) and its output to `docs/report/examples/<case>.txt`: `curl-socks5h.txt`, `curl-bad-password.txt`, `curl-refused.txt`, `socks5ctl-metrics.txt`, `socks5ctl-users.txt`, `socks5ctl-user-add-del.txt`, `socks5ctl-get-set.txt`, `socks5ctl-log.txt`, `socks5ctl-watch.txt` (three `-w 1` blocks). It fails if a default port is busy and stops every process it started on exit. The same cases are the team's demo script (BR-006).

### Diagrams

The skill's workflow (`diagram-design` SKILL.md §9–§10) produces each source; `make diagrams` runs `tools/diagrams/export.sh`, which, per `docs/diagrams/*.html`, runs from the skill directory:

```sh
python3 scripts/self_check.py "$src"
python3 scripts/verify_geometry.py "$src"
python3 scripts/export_svg.py "$src" "docs/diagrams/export/$slug.svg" --system-fonts
python3 scripts/export_png.py "$src" "docs/diagrams/export/$slug.png" 2
```

then writes `docs/diagrams/export/exports.stamp` with every source as `in` and every export as `out`. It first runs `python3 -c "import playwright"` and fails with the skill's install hint if that fails (criterion 24). The diagram check is `stamp.sh check docs/diagrams/export/exports.stamp --expect 'docs/diagrams/*.html' --expect 'docs/diagrams/export/*.svg' --expect 'docs/diagrams/export/*.png'` (criterion 25). The report embeds the PNG (consistent rendering in Typst); the README and GitHub views use the SVG.

The diagrams D1 needs:

| Slug | Skill type | Shows | Sources | Report sections |
|---|---|---|---|---|
| `architecture-layers` | layer stack | `common` (buffer, parser, netutil, cli, log), `core` (selector, stm, resolver), `server` (`main.c`, `socks5/`, `access/`, `mgmt/`, `dissect/`), `client`; downward-only dependencies; `libcore.a` linked into both binaries | ADR-0017, ADR-0023 | 11 |
| `event-loop` | data flow | One loop thread: `poll()` over listeners, SOCKS sessions, management sessions, log and access-log drains; resolver workers with the bounded work queue, completion queue and self-pipe wake-up; deadlines feeding the `poll` timeout | ADR-0003, ADR-0004, ADR-0010, C-005 | 3, 11 |
| `session-state-machine` | state machine | The ADR-0021 states and transitions, per-state interest and deadline, `FAIL_WRITE` → `LINGER`, interruptions to `DONE` | ADR-0021, FR-011, FR-015 | 2, 11 |
| `connect-request-sequence` | sequence | SOCKS client, proxy, resolver pool, DNS, destination: method negotiation, RFC 1929 auth, request with ATYP `03`, resolution, a refused first attempt and a successful second, reply `00`, relay with half-close, access record | FR-001–FR-007, ADR-0018 | 2 |
| `mgmt-session-lifecycle` | state machine | Connect, greeting, `UNAUTHENTICATED`, `LOGIN` success and failure limits, `AUTHENTICATED`, `QUIT`, idle timeout, line too long, revocation on user delete | S5MP §3, ADR-0006, ADR-0007 | 2 |
| `s5mp-message-examples` | sequence | Client and server exchanging `LOGIN`, `METRICS` (multi-line reply ending in `.`), `SET` with `-ERR`, `USER ADD`, `LOG`, `QUIT`, with exact lines | S5MP §2.1, §4, §7 | 2 |
| `lab-deployment` | deployment | Compose network: proxy (profile, optional gdbserver or valgrind), mock destinations, mock DNS, load generator, monitor (`socks5ctl -w`), access-log tail, the profile service with `SYS_ADMIN` | ADR-0016 | 7 |

### `tools/dist/dist.sh` (`make dist`)

```text
dist.sh
  preflight      top level, tools (git make tar gzip sha256), clean tree, not shallow
  clone          git init; fetch HEAD (+ exact tag); set branch, origin; drop FETCH_HEAD
  verify-clone   rev-list --count and HEAD equal to the source
  pack           tar the clone as <name>/ into $work/<name>.tar.gz
  verify-tar     extract into $work/x; required paths present
  build-test     in $work/x/<name>: report and diagram checks, make, make test,
                 README check, git status --porcelain empty
  publish        binary archive, .sha256 files, mv into dist/, print summary
```

Details:

- **Clean tree** (criterion 31): `git status --porcelain=v1 --untracked-files=normal`; any output refuses with the list.
- **Shallow** (criterion 32): `git rev-parse --is-shallow-repository` is `true` → refuse with `git fetch --unshallow`.
- **Clone** (criterion 33): `git init -q "$work/<name>"`, then `git fetch -q --no-tags "$top" "HEAD:refs/heads/$branch"` when on a branch, or `git fetch -q --no-tags "$top" HEAD` and `git checkout -q --detach FETCH_HEAD` when detached; the exact tag from `git describe --exact-match --tags HEAD`, if any, is fetched as `refs/tags/<tag>`; `git remote add origin "$DIST_ORIGIN_URL"`; `rm -f .git/FETCH_HEAD`. Fetching `HEAD` from a local path brings its full ancestry and nothing else, so personal branches never ship.
- **Name** (criterion 34): `ProxySOCKS5-$(git describe --tags --always --abbrev=7)`; `tar -cf - -C "$work" "<name>" | gzip -9 > …` with `COPYFILE_DISABLE=1` so macOS `tar` adds no `._*` files.
- **Build environment** (criterion 35): `env -u PROFILE -u CC -u CFLAGS -u CPPFLAGS -u LDFLAGS -u MAKEFLAGS -u WRAPPER make -j"$(getconf _NPROCESSORS_ONLN)"`, then the same for `make test`. The extracted copy is what the graders get, so building it is the real BR-003 check, and building after packing keeps outputs out of the tarball.
- **Binary archive** (criterion 38): `<os>` is `linux` or `darwin`, `<arch>` is `uname -m` (`x86_64`, `arm64`, `aarch64`); top directory `<name>-<os>-<arch>/`.
- **Checksums** (criterion 37): `(cd "$work/out" && sha256_file <f>)` written as `<hex>  <f>`.
- **Atomicity** (criteria 35, 39): every output is written under `$work/out` and moved into `dist/` only after all steps pass. `work=$(mktemp -d)` with `trap 'rm -rf "$work"' EXIT` and `trap 'exit 130' INT TERM`.

`tools/dist/check-readme.sh [--bin DIR]` implements criteria 27–30: required H2 headings, no `*(pending)*`, every relative link target and every backticked path in the "Materials" table exists, and each `<!-- usage: P -->` block equals `DIR/P -h` (default `bin/`) byte for byte, with exit status 0.

### `tools/dist/README.md`: release checklist (BR-024)

1. **Ready.** Every D1 ticket closed; CI green on the `main` commit; `docs/staff-questions.md` answers recorded and applied (BR-023); `capture-examples.sh` rerun, `make diagrams` and `make report` rebuilt and the PDF read end to end by two members; stress results and charts committed (NFR-004, NFR-005); `git shortlog -sn` shows every member (BR-001).
2. **Tag.** On an up-to-date `main` at that commit: `git tag -a d1 -m "First delivery"`, `git push origin d1`.
3. **Linux build** (reference, ADR-0011), on Linux x86_64 with the build prerequisites: `make dist`. Keep `ProxySOCKS5-d1.tar.gz`, its `.sha256`, and the `linux-x86_64` binary archive and its `.sha256`.
4. **macOS build**: checkout `d1`, `make dist`; keep only the `darwin-<arch>` binary archive and its `.sha256`. Its source tarball is not published, so there is one source tarball.
5. **Verify**: `sha256sum -c *.sha256` (or `shasum -a 256 -c`); extract the source tarball elsewhere, `git log --oneline | wc -l` matches, `make && make test` pass.
6. **Campus ITBA**: upload `ProxySOCKS5-d1.tar.gz` before the deadline (a late upload caps the grade, BR-008); record the upload time.
7. **GitHub Release** `d1`: `gh release create d1 dist/ProxySOCKS5-d1.tar.gz dist/*.sha256 dist/ProxySOCKS5-d1-*-*.tar.gz docs/report/report.pdf --title "First delivery" --notes-file <notes>`; notes give the commit, the tarball SHA-256, the platforms of the binaries and how to verify.
8. **Check what was published**: download the Release assets and the Campus file; both tarballs have the same SHA-256 (criterion 41).
9. **Demo**: rehearse the cases in report §7 with `capture-examples.sh` against the released build (BR-006).

### CI

`ci.yml` gains two jobs:

| Job | Runner | Steps |
|---|---|---|
| `report-fresh` | ubuntu | checkout; `sh tools/report/check.sh`; `sh tools/lib/stamp.sh check docs/diagrams/export/exports.stamp …`; `python3 .agents/skills/diagram-design/scripts/self_check.py` and `verify_geometry.py` on every `docs/diagrams/*.html` (criterion 21) |
| `report-tools` | ubuntu | `sh tools/report/install-toolchain.sh` (cached by `toolchain.env` hash); `include_test.sh`; `build_test.sh`, including the two-build determinism check (criteria 5–17) |

`report-fresh` needs no toolchain, so it runs in seconds; `report-tools` also proves the installer works on Linux. 0001/T8's `dist` job runs `make dist`, which repeats the freshness checks inside the extracted copy. `tooling.yml` runs `sh -n` and the `*_test.sh` files under `tools/lib/`, `tools/report/` and `tools/dist/`.

## Data and state

- **Stamps** are the only state. `report.stamp` and `exports.stamp` are written only by their build scripts, after a successful render, and committed with the outputs. A stamp and its outputs change in the same commit.
- **Report dependency list**: produced per build by `include.lua` into a temporary file, consumed by `build.sh`, never committed except as `in` records.
- **`dist.sh` working directory**: one `mktemp -d` per run holding the clone, the tarball, the extraction and `out/`; owned by the script and removed on every exit.
- **Outputs in `dist/`**: ignored by git (`.gitignore` has `/dist/`); files for the same name are replaced atomically by `mv`.

## Failure handling

| Failure | Effect | Cleanup |
|---|---|---|
| Section lint, metadata lint, include or link error | `make report` exits 1 with `file: reason` | Temporary output removed; committed PDF and stamp untouched |
| No usable runner, or Docker pull fails | Exit 1 with install commands | Nothing written |
| PDF over 10 MiB | Exit 1 with the size | Temporary PDF removed |
| Toolchain checksum mismatch | `install-toolchain.sh` exits 1 | Download directory removed; install directory untouched |
| Stale report or diagrams | `check.sh` exits 1 with `stale:` lines | None needed |
| Malformed stamp | Exit 2 | None needed |
| Playwright missing, skill check finding | `make diagrams` exits 1 | Exports and stamp untouched (written to a temporary directory first) |
| Dirty or shallow tree | `make dist` exits 1 before cloning | `$work` removed |
| Clone count or `HEAD` mismatch | Exit 1 | `$work` removed |
| Missing required path in the tarball | Exit 1 naming it | `$work` removed |
| Freshness, `make`, `make test`, README check fail in the extracted copy, or the build dirties it | Exit 1; the failing command's output is already on the terminal | `$work` removed; `dist/` unchanged |
| `SIGINT`/`SIGTERM` | Exit 130 | `$work` removed by the `EXIT` trap |
| `capture-examples.sh` port busy or a command fails | Exit 1 | Every started process killed; partial example files removed |

## Decisions

- ADR-0014: Markdown in `docs/report/`, pandoc, committed PDF, CI freshness. This spec chooses the Typst PDF engine over LaTeX: one binary per tool instead of a TeX distribution of several hundred MB, embedded fonts so output does not depend on installed fonts, and fast builds. The choice is easy to reverse (only the template and engine flag change), so it stays here rather than in an ADR.
- Freshness by content-hash stamp, not mtime or git commit order: checkouts reset mtimes, and commit order fails for uncommitted work. The check needs no rendering tools, so CI and graders can run it. This implements ADR-0014's "older than its sources" without changing it.
- Precise dependencies from the filter rather than "any file under `docs/`": a PR touching an ADR the report does not include does not force a rebuild, which limits PDF churn and binary conflicts. A PR that edits an included source (RFC, README sections, extensions, ADR index) must rebuild the PDF; that is the cost of single-source reuse, and squash merges keep one PDF version per PR in `main`'s history.
- Report embeds PNG diagrams, README uses SVG: Typst's SVG renderer supports less CSS than a browser, while Playwright's PNG matches what the author reviewed.
- ADR-0013: `make dist` packs before building and builds the extracted tarball, so it tests exactly what graders receive.
- ADR-0016: no Docker needed for the graded build; Docker is one optional runner for the report.
- ADR-0023: target table gains `report` and `diagrams` (updated in T1 and T3).
- BR-010: usage text lives in the programs; the README check and the report include make the arguments document a one-place change.

## Test plan

Shell tests in the style of `tools/agents/git-guardrails_test.sh`, run by `tooling.yml`:

- **`tools/lib/stamp_test.sh`**: write then check is fresh; edit an `in` file → `changed`; delete it → `missing`; new file matching `--expect` → `unlisted`; edited `out` → `changed`; path with a space refused at write (exit 2); truncated stamp line → exit 2; mtimes changed with `touch` → still fresh (criterion 20).
- **`tools/report/include_test.sh`** (needs pandoc, so it runs in the `report-tools` job, never skipped): fixtures under `tools/report/testdata/` for a whole-file include, `drop-title`, `section` with nested subsections, missing section, duplicate section, `shift`, `as=text`, `../` path, absolute path, missing file, nested include, relative link in an included file, link whose text is the path, external link, `.svg` image, missing image; each asserts the produced Markdown (`pandoc -t markdown`) or the error message, and the dependency list.
- **`tools/report/build_test.sh`**: section lint with a missing, extra, misnamed and retitled file; empty `members`; a member without `id`; the produced stamp lists every include. With a runner available: two builds produce identical PDFs (criterion 16).
- **`tools/dist/dist_test.sh`**: builds a temporary git repository with a minimal `Makefile` (`all`, `test`), `README.md`, `src/`, fake `docs/report/report.pdf` with a fresh stamp, an empty diagram stamp, and stub `bin/` programs for the README check; then asserts: untracked file → refused, nothing in `dist/`; staged change → refused; shallow clone (`git clone --depth 1 file://…`) → refused; failing `make test` → exit 1, `dist/` empty; stale stamp → exit 1; a `make` that writes a tracked file → exit 1; an extra local branch never appears in the tarball; success → tarball's top directory, `.git` present, `rev-list --count` equal, `origin` URL equal to `DIST_ORIGIN_URL`, no `FETCH_HEAD`, no `._*` entries, `.sha256` files verify, binary archive holds the four files; tagged `HEAD` → name uses the tag; `PROFILE=asan` in the environment does not reach the inner `make`; `kill -INT` mid-build leaves no `$work`.
- **`tools/dist/check-readme_test.sh`**: missing heading, leftover *(pending)*, dead link, usage block differing by one byte, `-h` exiting 1.
- **CI**: `report-fresh` and `report-tools` on every PR; `dist` (0001/T8) on every PR with full history.
- **Manual, recorded in the T1 and T7 PRs**: the PDF opened on Linux and macOS viewers; ADR ASCII diagrams render with box-drawing characters; every diagram legible at 100 % zoom.
