# Build, CI and test harness

Tracking issue: #17

## Problem

The repository has no build, no tests and no CI gate for C code: `tooling.yml` only checks shell hooks and skill links. Every other spec needs a `make` that builds `bin/socks5d` and `bin/socks5ctl` in the five profiles, a place and a runner for `check` unit tests, protocol conformance and end-to-end harnesses that drive a running **proxy**, and a CI that enforces all of it on Linux and macOS for every PR (NFR-018). Without this, the definition of done in `docs/specs/README.md` cannot be checked, and the grading conditions on non-blocking I/O and partial transfers (BR-007) have no automated evidence.

## Requirements covered

- C-001: C11, `-std=c11 -pedantic`, POSIX.1-2008.
- C-002: build with `make` from a root `Makefile`.
- C-003: `check` linked only into test binaries, pending staff approval (question 1).
- C-007: course material is never built, linked or formatted.
- NFR-016: clean under ASan, UBSan and valgrind through the unit, conformance and stress-smoke suites.
- NFR-018: CI gate with `-Werror`, unit tests, sanitizers, static analysis, format check, conformance and a 500-**session** stress smoke on every PR.
- NFR-022: build profiles `release`, `debug`, `asan`, `tsan`, `profile` (the lab half belongs to 0006).
- NFR-023: Linux reference platform, macOS builds and passes tests.
- NFR-025: pass criteria reused by the stress smoke.
- NFR-005: stress runs reproducible from `tools/`, with parameters and environment recorded.
- FR-012: the harness asserts a clean exit on `SIGTERM`.
- BR-004: README build section (where artifacts end up, how to build).
- BR-022: definition of done, made checkable.

## Behaviour

### Build (ADR-0023, ADR-0016)

1. WHEN `make` runs at the root with no arguments THE build MUST compile both programs with `PROFILE=release` into `build/release/` and place `bin/socks5d` and `bin/socks5ctl`, and MUST run `tools/agents/ensure-git-hooks.sh` (C-002, ADR-0015).
2. THE build MUST compile every C file with `-std=c11 -pedantic -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -MMD -MP`, in every profile, on Linux and macOS (C-001, NFR-018, NFR-023).
3. WHEN `PROFILE` is one of `release`, `debug`, `asan`, `tsan`, `profile` THE build MUST add exactly that profile's flags from ADR-0016 and write objects only under `build/<profile>/` (NFR-022).
4. WHEN `PROFILE` has any other value THE build MUST stop before compiling, with a message listing the valid profiles.
5. WHEN `make <profile>` runs for `release`, `debug` or `profile` THE build MUST build both programs in that profile. WHEN `make asan` or `make tsan` runs THE build MUST build both programs and run every unit test in that profile (NFR-016, definition of done item 2).
6. WHEN the profile changes between two builds THE build MUST leave `bin/socks5d` and `bin/socks5ctl` identical to the binaries of the most recent profile built, even if that profile's objects were already up to date.
7. WHEN a header changes THE build MUST recompile every object that includes it; WHEN a header is deleted together with its includes THE build MUST NOT fail on a stale dependency file.
8. THE build MUST compile `src/common/` and `src/core/` once per profile into one static archive that both programs link (ADR-0017).
9. THE build MUST NOT compile, link, lint or format any file under `reference/` (C-007).
10. WHEN `check` is not installed THE build MUST still build both programs, and `make test` MUST fail with a message naming the package to install (C-003, ADR-0016 consequences).
11. THE build MUST link `check` only into test binaries; `bin/socks5d` and `bin/socks5ctl` MUST NOT depend on it (C-003).
12. WHEN `make -j<n>` runs from a clean tree THE build MUST produce the same artifacts as a serial build.
13. WHEN `make clean` runs THE build MUST remove `build/` and `bin/` and nothing else.

### Unit tests

14. WHEN `make test` runs THE build MUST build one test binary per `tests/**/*_test.c` in the current profile, run all of them even after a failure, print one summary line with the number of binaries run and failed, and exit non-zero if any failed or if none were found.
15. WHEN a test binary registers no test case THE runner MUST count it as failed.
16. WHEN a test crashes, times out or trips a sanitizer THE runner MUST report that test as failed and continue with the next binary.
17. WHEN `WRAPPER` is set (for example to a valgrind command line) THE runner MUST run every test binary under it, with `check` forking disabled and its timeouts scaled, and MUST fail the run when the wrapper reports an error through its exit status (NFR-016).
18. WHEN tests run in the `asan` profile THE runner MUST make undefined behaviour abort the test and, on Linux, MUST enable leak detection (NFR-016).

### Static checks

19. WHEN `make format-check` runs THE build MUST exit non-zero and list the files when any `.c` or `.h` under `src/` or `tests/` differs from `.clang-format`; `make format` MUST rewrite them in place (NFR-018).
20. WHEN `make lint` runs THE build MUST run `cppcheck` and `clang-tidy` over `src/` with the project's compile flags and MUST exit non-zero on any finding (NFR-018).

### Conformance and end-to-end harness

21. WHEN `make conformance` runs THE build MUST build both programs in the current profile and run `pytest` over `tools/conformance/` against those binaries, passing `WRAPPER` and the profile's sanitizer options to every **proxy** it starts (NFR-016, NFR-018).
22. THE conformance harness MUST provide a fixture that starts `socks5d` on free loopback ports with known **users**, waits until both listening ports accept, and on teardown sends `SIGTERM` and fails the owning test unless the **proxy** exits with status 0 within 10 s and its stderr holds no sanitizer or valgrind report (FR-012, NFR-016).
23. THE conformance harness MUST let a test apply **settings** (for example `allow-loopback on`, `no-auth on`, short timeouts) through the **management protocol** before it starts, so loopback mock **destinations** are reachable (FR-013, docs/rfc/s5mp-v1.md §6).
24. THE conformance harness MUST provide in-process mock **destinations**: echo, sink (reads, counts and keeps the bytes), source (writes a known stream), silent (accepts, never reads), reset (accepts, then sends RST), and a refused port.
25. THE conformance harness MUST provide a chunked sender with the modes whole, byte-by-byte, random split and pipelined (all **handshake** messages in one write), where the random mode takes a seed that the test report prints and an environment variable can fix (NFR-003, FR-011).
26. THE conformance harness MUST distinguish, when a connection ends, an orderly close (FIN) from a reset (RST), and MUST read a **reply** to its exact length with a timeout (FR-015).
27. WHEN a tool the harness needs (`pytest`, `curl`, a mock's port) is missing THE harness MUST fail with a message, never skip, so CI cannot pass by skipping.
28. THE end-to-end suite MUST fetch a file of at least 1 MiB through the **proxy** with `curl --socks5-hostname` and with `curl --socks5`, verify its SHA-256, and drive `socks5ctl` through `METRICS`, `USERS`, `USER ADD`, `USER DEL`, `GET`, `SET` and `LOG`, checking replies and exit status 0 on `+OK` and 1 on `-ERR` (FR-005, FR-053, docs/rfc/s5mp-v1.md §8).

### Stress smoke

29. WHEN `make stress-smoke` runs THE build MUST start the **proxy** in the current profile, an echo mock and the load generator, open 500 **sessions**, hold them 30 s with a 64-byte echo per **session** every second, and exit non-zero unless the run has zero connect, **reply**, **authentication** and unexpected-close failures, handshake p99 ≤ 1 s, echo p99 ≤ 100 ms, and a clean **proxy** exit (FR-001, NFR-018, NFR-025, NFR-016).
30. THE stress smoke MUST write `env.json`, `params.json`, `summary.csv`, `timeseries.csv` and `proxy.log` under `build/stress-smoke/<run-id>/` (NFR-005).

### CI (NFR-018, ADR-0011)

31. WHEN a PR is opened or updated, and on every push to `main`, CI MUST run `make`, `make test` and `make asan` on `ubuntu-latest` and on `macos-latest`.
32. CI MUST run on Linux only: unit tests under valgrind, `make tsan`, `make lint`, `make format-check`, `make conformance` under the `asan` profile and under valgrind, `make stress-smoke` under the `asan` profile, and the `make dist` checks (ADR-0013).
33. CI MUST NOT need repository secrets for any PR job, so PRs from forks run the same gate.
34. A nightly scheduled workflow, also startable by hand, MUST run the full stress Tests A and B from 0006 on Linux in the `release` profile and upload their `docs/report/stress/<run-id>/` directories as artifacts without committing them (NFR-004, NFR-005).
35. Each CI job MUST keep a stable name, so branch protection can require it.

### Definition of done

36. Each item of the definition of done in `docs/specs/README.md` that a machine can check MUST map to a named command and a required CI job (items 1, 2 and 6); the others (items 3, 4, 5) MUST map to the review step that checks them.

## Edge cases

| Case | Covered by |
|---|---|
| `PROFILE=foo` | criterion 4; T1 self-check |
| `make asan` then `make`: `bin/` must hold the release build | criterion 6; T1 self-check |
| No objects yet in `src/common`, `src/core` or outside `main.c` (empty archive on macOS `ar` fails) | criterion 8; T1 builds with empty layers |
| Header deleted with its includes | criterion 7 (`-MP`) |
| `check` absent, only `make` and a compiler present (graders) | criteria 10, 11 |
| `check.h` macros warn under `-pedantic -Werror` | criterion 2; check headers included as system headers |
| LeakSanitizer unsupported on macOS | criterion 18; `detect_leaks` set on Linux only |
| ASan and TSan abort with "unexpected memory mapping" on Ubuntu 24.04 kernels | criteria 31, 32; CI lowers `vm.mmap_rnd_bits` before sanitizer runs |
| Test binary crashes, hangs or leaks | criterion 16; `harness_test` in T1 |
| Test file with zero test cases | criterion 15; `harness_test` in T1 |
| `check` timeouts too short under valgrind | criterion 17 (`CK_TIMEOUT_MULTIPLIER`) |
| Free port taken between selection and `bind` | criterion 22; fixture retries startup |
| Proxy fails to start, crashes mid-test or leaks at exit | criterion 22; harness self-test with a fake binary |
| Test interrupted (Ctrl-C): no orphan proxies or mocks | criterion 22; fixtures kill their process group in finalizers |
| Random split not reproducible | criterion 25; seed in report header |
| Kernel coalesces byte-by-byte writes | criterion 25 is best effort; parsers are proven byte-by-byte in unit tests (0003) |
| Reply lost to RST on close | criterion 26 |
| `curl`, `pytest` or Go missing on a runner | criterion 27 |
| Low `RLIMIT_NOFILE` for 500 sessions | criterion 29; smoke raises the soft limit and fails with the limit in the message |
| Scheduled workflows run only from the default branch | criterion 34; manual dispatch for branches |
| `make dist` needs full history | criterion 32; checkout with `fetch-depth: 0` |
| `clang-format` version drift between machines | criterion 19; CI version is authoritative and pinned |

## Out of scope

- The Go load generator, Go mocks, mock DNS, Test A/B runners, the Docker Compose lab and its `lab`, `lab-down`, `lab-tmux` targets: 0006. This spec only wires the smoke and the nightly workflow to them.
- `make dist`, the report pipeline and its PDF freshness check: 0007. This spec only runs `make dist` in CI.
- The conformance cases for each protocol behaviour: they land with the 0003, 0004 and 0005 tickets that implement the behaviour (definition of done item 1). This spec provides the harness, the first case, and the coverage matrix in `design.md` that assigns every row of the edge-case research to an owner.
- Firefox and Chromium runs from the edge-case research: manual demo checks, not CI.
- Code coverage reports and release publishing (ADR-0013).
