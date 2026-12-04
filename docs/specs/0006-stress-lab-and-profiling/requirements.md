# Stress, lab and profiling

Tracking issue: #22

## Problem

The report must say how many simultaneous **sessions** the **proxy** supports and how throughput degrades as **sessions** grow (NFR-004), and those numbers must be reproducible from `tools/` with their parameters and environment recorded (NFR-005). No tool in the repository can produce them: there is no load generator that holds raw SOCKS5 **sessions** open, times each **handshake** phase, counts every **reply** code and measures latency without coordinated omission; no mock **destinations** or mock DNS for load; no runner that applies the NFR-025 pass criteria and the no-proxy reference run; and no script that turns results into the two report charts. 0001's stress smoke and nightly workflow are wired to these tools but cannot run without them. Developers on macOS also lack the reference Linux environment with perf and valgrind (ADR-0011), and nobody can watch the **proxy**, its mocks and its **metrics** side by side. This spec builds the Go load generator, the Go mocks and mock DNS (ADR-0012), the Test A and Test B runners with their results layout and `plot.py` (research #6), the Docker Compose **lab** (ADR-0016) and the profiling scripts.

## Requirements covered

- NFR-004: stress results answer the maximum simultaneous **sessions** and the throughput degradation.
- NFR-005: runs reproducible from `tools/`, parameters and environment recorded in `docs/report/stress/<run-id>/`.
- NFR-025: step pass criteria, 30 s holds, 60 s confirmation, a no-proxy run for every load point, generator-bottleneck check, one host with pinned cores by default.
- NFR-022: the lab half (Docker Compose **lab**, `lab`, `lab-down`, `lab-tmux`); profiles come from 0001.
- FR-001: Test A demonstrates at least 500 and the 1000 target.
- FR-007: the generator counts failures per **handshake** phase and per **reply** code.
- FR-006, FR-013: the mock DNS and lab scenarios exercise sequential **connection attempts** and the loopback deny.
- FR-054: the lab monitor runs the **management client** in watch mode.
- NFR-006: Test B reports per-session throughput spread and Jain's fairness index.
- NFR-008, NFR-009, NFR-010: heartbeats stay inside the **relay** idle timeout; Test A1 observes the max-clients rejection; Test A2 classifies descriptor exhaustion.
- NFR-011: tool credentials never appear in argv, logs or results; the lab keeps the **management protocol** on loopback.
- NFR-023: recorded numbers are Linux numbers; macOS runs are labelled development runs (ADR-0011).
- C-003: tools stay out of the graded binaries; staff question 2 is an open risk (see Out of scope).

## Behaviour

### Go module and mocks (ADR-0012)

1. THE tools MUST live in one Go module rooted at `tools/` that builds with `go build ./...` using only the Go standard library, and `go vet ./...`, `gofmt -l` and `go test -race ./...` MUST pass in CI (C-003, ADR-0012).
2. THE `mocks` program MUST serve any combination of the modes echo, sink, source, slow and reset, each on its own listen addresses, in one process: echo writes back every byte it reads; sink reads and discards; source writes an endless known byte pattern; slow waits a configured delay, then echoes at a configured byte rate, where rate 0 never reads; reset reads up to a configured number of bytes or waits a configured delay, then closes with RST (ADR-0012, ADR-0016).
3. THE mocks MUST use one fixed-size buffer per connection, MUST respect TCP flow control (never buffer more than one buffer of unwritten data per connection), and MUST raise their soft `RLIMIT_NOFILE` to the hard limit at start (NFR-003, NFR-005).
4. WHEN a client connects to the mocks' stats address THE mocks MUST write one `name value` line each for `conns_current`, `conns_total`, `bytes_in`, `bytes_out` and `core_max_pct` (the busiest of the process's allowed CPUs since the previous stats read), then close (NFR-025).

### Mock DNS (FR-006, ADR-0016)

5. THE `mockdns` program MUST answer UDP DNS queries (RFC 1035) for `A`, `AAAA` and `ANY` from a zone file, returning every matching address of a name in file order, so one name can map to several addresses of which some are dead or refuse connections (FR-006).
6. WHEN a name is absent THE mock DNS MUST answer `NXDOMAIN`; WHEN the name exists without records of the asked type it MUST answer `NOERROR` with no answers; WHEN the zone marks a name `servfail` it MUST answer `SERVFAIL`; WHEN the zone marks a name with `delay <d>` it MUST answer after `d` (FR-007, NFR-008).
7. WHEN a query is malformed, has `QDCOUNT ≠ 1`, or is a response THE mock DNS MUST drop it or answer `FORMERR` without crashing; WHEN the answer would exceed 512 bytes it MUST truncate to whole records and set `TC` (RFC 1035 §4.2.1).

### Load generator: sessions and measurement

8. THE `loadgen` program MUST implement the SOCKS5 client itself (RFC 1928, RFC 1929), offering only method `0x02` by default, and MUST send `CONNECT` to IPv4, IPv6 or domain-name **destinations** exactly as given (ATYP `0x01`, `0x04`, `0x03`) (FR-002–FR-005).
9. FOR every **session** THE generator MUST timestamp the scheduled open, TCP connect completion, the method selection, the authentication status and the **reply**, and MUST record TCP connect, method, authentication, **request** and total **handshake** latency, the total measured from the scheduled open time (NFR-025).
10. THE generator MUST classify every failed open into exactly one of: `fail_connect` (connect error, or reset or EOF after at least one handshake byte was sent but before the method selection arrived, other than the next case), `rejected_by_cap` (TCP connect succeeded and the **proxy** closed or reset with zero bytes of method selection while the max-clients cap was expected to be exceeded), `fail_method` (`0xFF` or a malformed selection), `fail_auth` (non-zero RFC 1929 status), `fail_reply_<code>` per non-zero **reply** code, or `fail_other`, and MUST count a closed or reset established **session** before ramp-down as `closed_unexpected` (FR-007, NFR-009).
11. WHEN `rejected_by_cap` is not expected for a load point THE generator MUST count a zero-byte close after connect as `fail_connect` (NFR-025).
12. THE generator MUST schedule session opens, heartbeats, probes and request-response transactions on an open model (event *k* at `start + phase + k·interval`, independent of completions) and MUST measure every latency from the scheduled time, not from the actual send time (NFR-025, research #6 §1).
13. Every echoed payload MUST carry the session number, a sequence number and its scheduled time, and THE generator MUST verify each echo byte for byte and count mismatches in `payload_mismatch`; any mismatch fails the load point (FR-014, NFR-007).
14. THE generator MUST record latencies in log-linear histograms with at least three significant digits from 1 µs to 1 h, MUST write each metric's full distribution as an HdrHistogram `.hgrm` percentile file, and MUST compute p50, p90, p99, p99.9 and max from the histogram (NFR-005).
15. WHEN started with `-direct` THE generator MUST connect straight to the **destination** with the same schedule and workload, skipping the SOCKS **handshake**, and mark its rows `proxied=false` (NFR-025).

### Load generator: workloads

16. In `hold` mode THE generator MUST open sessions in steps of a given size up to a target at a given open rate, keep every **session** open with a payload of a given size echoed at a given interval, hold each step for a given time (default 30 s), and emit one result row per step; WHEN told to continue past the target it MUST keep adding steps until a step fails (NFR-025, FR-001).
17. In `bulk-down` and `bulk-up` mode THE generator MUST open N **sessions** before a warm-up (default 10 s, discarded), then for a sustain window (default 60 s) read from a source mock or write to a sink mock as fast as TCP allows, while one extra probe **session** echoes 64 bytes every 100 ms through an echo mock (NFR-004, NFR-006).
18. In `rr` mode THE generator MUST open N **sessions** and have each send S bytes at a given per-session rate and read the S-byte echo, recording every transaction's latency from its scheduled time (NFR-004).
19. In `churn` mode THE generator MUST open and immediately close **sessions** at each rate of a given ladder for a given time per rate, and report the highest rate with zero failures and **handshake** p99 within threshold as the sustainable open rate R (research #6 §3).
20. THE `probe` subcommand MUST run one **handshake** to one **destination**, print the outcome, the **reply** code and the phase timings on one line, and exit 0 only if the outcome matches an optional expected **reply** code (FR-007).
21. FOR bulk points THE generator MUST report aggregate goodput measured at the receiving end (the generator for `bulk-down`, the sink mock's stats for `bulk-up`), per-session goodput min, p10, p50 and p90, and Jain's index (Σx)²/(N·Σx²) over the sustain window (NFR-004, NFR-006).

### Pass criteria and validity (NFR-025)

22. A load point MUST pass only when, over its whole window: every scheduled **session** reached reply `0x00` (P1), except sessions expected to be `rejected_by_cap`, all of which were; every `fail_*` count and `payload_mismatch` is 0 (P2, P3); `closed_unexpected` is 0 (P4); **handshake** p99 ≤ 1 s (P5); echo p99 ≤ 100 ms (P6). Thresholds MUST be parameters with these defaults and MUST be written to `params.json` (NFR-025).
23. A load point MUST be valid only when schedule lag p99 ≤ 10 ms and no generator or mock CPU averaged more than 80 % over the window (P7), and its no-proxy reference row at the same point passed with P7; for bulk points the reference goodput MUST also be at least 1.5 times the proxied goodput. An invalid row MUST be kept with `valid=false` and the failing check in `notes` (NFR-025).
24. WHEN a step fails THE `notes` column MUST name the first failing criterion and the cause class from research #6 §3 that the observed counters indicate (`EMFILE`, listen overflow, ephemeral ports, event loop, memory, or `unknown`) (NFR-004, NFR-010).
25. THE generator MUST exit 0 when every point passed and was valid, 1 when a point failed, 2 when a point was invalid and none failed, and 3 on a usage or setup error (NFR-005).
26. AT start THE generator MUST raise its soft `RLIMIT_NOFILE` to the hard limit and MUST exit 3 with both numbers when the limit is below the planned sessions + 64, or when the planned sessions per (source address, **destination**) pair exceed the ephemeral port range (NFR-009, research #6 §6).
27. THE generator MUST take SOCKS credentials only from the `LOADGEN_USER` and `LOADGEN_PASS` environment variables, and MUST NOT write the password to stdout, stderr or any result file (NFR-011).

### Results (NFR-005)

28. Every run MUST write one directory `docs/report/stress/<run-id>/`, with `<run-id>` = `YYYYMMDDTHHMMSSZ-<test>-<short-commit>`, holding `env.json`, `params.json`, `summary.csv`, `timeseries.csv`, `hist/<point>-<rep>-<metric>.hgrm`, `proxy.log`, `settings.txt` and a `README.md` stub, with the schemas of research #6 §8 plus the `payload_mismatch` column (NFR-005).
29. `env.json` MUST be captured from the running system, never from requested values: git commit, branch and dirty flag; build profile and compiler version; the **proxy**'s **settings** read back with `SETTINGS`; the soft and hard `RLIMIT_NOFILE` and CPU affinity of the **proxy**, generator and mock processes; OS, kernel, distribution, CPU model, cores, governor, SMT, RAM, virtualization; topology; and the sysctls of research #6 §6 for the platform (NFR-005, NFR-023).
30. Each run MUST record, per load point and second, the **proxy**'s CPU, RSS and descriptor count, listen overflows and `TIME-WAIT` sockets when the platform exposes them, and leave the columns empty otherwise (NFR-004, NFR-010).

### Stress runners (research #6, NFR-025)

31. `tools/stress/run.sh <test>` MUST run `A0` (open rate), `A1` (defaults, target 1000, steps of 100 up to 1200 with `rejected_by_cap` expected above 1000), `A2` (max-clients raised, continue past target until failure, then a 60 s confirmation hold at the last passing level), `B-bulk-down`, `B-bulk-up` (N over 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000 and further up to the A2 maximum) and `B-rr` (S over 64 B, 1 KiB, 4 KiB, 16 KiB, 64 KiB, 1 MiB at 50 %, 80 % and 100 % of the B-bulk capacity at the same N), with 3 repetitions per point, A-idle (64 B every 10 s) and A-active (1 KiB every 62.5 ms) variants for A1 and A2, and a 300 s run for the 500 and 1000 points (NFR-004, NFR-025, FR-001).
32. THE runner MUST build the **proxy** with `make release`, run the reference (`-direct`) pass of every point before the proxied pass, keep authentication on, set only the **settings** the test varies through `socks5ctl SET` (plus `allow-loopback on` when the mocks are on loopback), and record them (NFR-025, ADR-0008, FR-013).
33. By default THE runner MUST pin the **proxy**, generator and mocks to disjoint CPU sets on one Linux host and MUST refuse to start when the host has too few CPUs, the tree is dirty, or the build profile is not `release`, unless an override variable is set, in which case `env.json` and `README.md` MUST say which check was overridden (NFR-025, NFR-005).
34. Between repetitions and points that close sessions THE runner MUST wait at least 5 s and until the `TIME-WAIT` count is back within 1 % of its baseline or 120 s have passed (research #6 §2).
35. WHEN the run ends, fails or is interrupted THE runner MUST stop every process it started, send `SIGTERM` to the **proxy**, record its exit status in `README.md`, and keep the partial results (FR-012).
36. ON macOS THE runner MUST run unpinned and label the run `development` in `env.json` and `README.md` (ADR-0011, NFR-023).

### Charts (NFR-004)

37. `tools/stress/plot.py <run-dir>...` MUST read only rows with `valid=true`, plot the median of the repetitions per point with min–max error bars, and write `docs/report/stress/max-sessions.{svg,png}` and `docs/report/stress/throughput.{svg,png}` (NFR-004).
38. THE max-sessions chart MUST show, against target sessions per step, the sessions established and failed, **handshake** p99 and echo p99 on a log axis with the P5 and P6 thresholds, vertical lines at 500, 1000 and the measured maximum annotated with the cause from `notes`, A-idle and A-active, and a caption with CPU, kernel, `RLIMIT_NOFILE`, max-clients and topology from `env.json` (NFR-004, FR-001).
39. THE throughput chart MUST show, against N on a log axis, aggregate goodput in MiB/s per bulk workload with its reference run dashed in the same colour, and a second panel with per-session goodput p50, a p10–p90 band and Jain's index (NFR-004, NFR-006).
40. WHEN a named run has no valid rows for a chart, or mixes reference-platform and development runs, THE script MUST exit non-zero with a message naming the run (NFR-023).

### Lab (ADR-0016, NFR-022)

41. `make lab` MUST build one image from the root `Dockerfile` with the **proxy** in `PROFILE` (default `release`) and the Go tools, and start with `compose.yaml` on one network the services proxy, mocks (all five modes), mockdns, loadgen, monitor and accesslog, returning once the **proxy** accepts on its SOCKS port (NFR-022).
42. THE proxy service MUST run under `gdbserver` (port published on host loopback only) or valgrind when `LAB_WRAP` is `gdbserver` or `valgrind`, and directly when it is `none` (default); any other value MUST fail before anything starts (ADR-0016).
43. THE proxy service MUST publish its SOCKS port on host `127.0.0.1` only, keep the **management protocol** on the container's loopback, and use the mock DNS as its resolver; the monitor MUST share the proxy's network namespace and run `socks5ctl -w` with credentials from the environment (NFR-011, FR-054, ADR-0007).
44. THE accesslog service MUST show the **proxy**'s **access records** live; the **proxy**'s stdout MUST reach that file through a pipe, so the access-log drain never writes to a regular file directly (ADR-0010).
45. THE loadgen service MUST run `hold` mode against the echo mock until stopped, with session count, open rate and heartbeat interval taken from environment variables (ADR-0016).
46. THE profile service MUST be the only service with `SYS_ADMIN`, MUST start only on demand, and MUST share the proxy's PID namespace (ADR-0016).
47. `tools/lab/selftest.sh` MUST check, against a running lab, with `loadgen probe`: `CONNECT` to the echo mock by IPv4 and by name gets `0x00`; the multi-address name gets `0x00` after the dead and refused addresses, with `connect_attempts` growing by the position of the open address in the order `getent ahosts` reports inside the proxy container; the loopback name gets `0x02`; an unknown name and the `servfail` name get `0x04`; the delayed name gets `0x04` after the resolve timeout; and it MUST exit non-zero on the first mismatch (FR-005, FR-006, FR-007, FR-013, NFR-008).
48. `make lab-down` MUST stop and remove every lab container, network and volume; `make lab-tmux` MUST start the lab when needed and open a tmux session with one pane per service plus a shell, and MUST fail with a message when tmux is missing (ADR-0016).

### Profiling

49. `tools/profile/{perf,massif,callgrind,heaptrack}.sh` MUST each run the `profile`-build **proxy** under its tool (or attach to a given PID where the tool supports it), drive a fixed loadgen workload, stop the **proxy** with `SIGTERM`, and write the raw output plus a readable report under `build/profile/<run-id>/`: a flame graph SVG for perf, `ms_print` for massif, `callgrind_annotate` for callgrind and `heaptrack_print` for heaptrack (ADR-0016).
50. WHEN a profiling tool is not available on the host (macOS, missing package, `perf_event_paranoid` too high) THE script MUST exit non-zero naming the missing piece and how to run it in the lab's profile service (ADR-0011).

## Edge cases

| Case | Covered by |
|---|---|
| Proxy accepts then closes at once above max-clients | 10, 22; A1 above 1000; `socks5c` test `zero_byte_close` |
| Reset after the reply but before the first heartbeat | 10 (`closed_unexpected`); `hold` test with the reset mock |
| Reply split across several reads, or arriving with early echo bytes | 8; `socks5c` test feeding the reply byte by byte |
| Reply `BND` with ATYP `0x03` or `0x04` | 8; `socks5c` test `bound_atyp` |
| Generator itself falls behind its schedule | 12, 23 (schedule lag, `valid=false`) |
| Generator or mock core saturated | 4, 23; T5 test with a forced busy loop |
| Echo returns wrong or reordered bytes | 13; `hold` test with a corrupting fake |
| Latency longer than the histogram range | 14; values clamp to the top bucket and are counted in `max` |
| `RLIMIT_NOFILE` hard limit too low | 3, 26 |
| More sessions per destination than ephemeral ports | 26; several mock ports and `-src` addresses |
| `TIME-WAIT` sockets from churn and repeated trials | 34 |
| Mocks on loopback denied by the proxy | 32 (`allow-loopback on`, recorded) |
| Bulk point where the reference is not 1.5× faster | 23 (`valid=false`), never plotted (37) |
| A1 steps above the cap | 10, 22, 31 |
| A2 never fails before the target | 16 (`continue past target`), 31 |
| Run interrupted with Ctrl-C | 35 |
| Dirty tree or debug build used for a recorded run | 33 |
| Host with fewer CPUs than the pinning plan | 33 |
| macOS: no taskset, no `/proc` | 30, 36 |
| GitHub-hosted runner (shared VM) | 29 (`virtualization`), 0001 criterion 34 |
| DNS query with compression pointers or `QDCOUNT=2` | 7; `mockdns` wire tests |
| Answer above 512 bytes | 7 (`TC`) |
| `getaddrinfo` reorders the multi-address answer (RFC 6724) | 47 (position read from `getent ahosts`) |
| Dead lab address answers `EHOSTUNREACH` instead of timing out | 47 accepts either; both precede the open address |
| Docker IPv6 not enabled | 41; `AAAA` scenario skipped with a printed notice, IPv4 still checked |
| Proxy stdout reader in the lab dies | 44; `tee` exit closes the pipe, the proxy logs `EPIPE` per 0004 |
| `perf` binary does not match the container's host kernel | 50; script searches `/usr/lib/linux-tools/*/perf` |
| Valgrind slows the proxy 20–50× | 49; profiling workloads are small and fixed |
| No valid rows, or reference and development runs mixed in one chart | 40 |

## Out of scope

- Using the lab's numbers as reference numbers: Docker Desktop and bridges are development environments (ADR-0011); recorded runs are on a Linux host.
- The resolver-pool stress run with domain names against the mock DNS: lab scenario only (47); sizing the pool is a follow-up of the first A2 run (ADR-0004).
- Cross-checks with wrk2, iperf3 and proxychains-ng (research #6 §7): manual, documented in `tools/stress/README.md`, not automated.
- A latency-versus-N third chart: the data is in `summary.csv`; not plotted in D1.
- Lab and profiling in CI: CI runs only the stress smoke and the nightly runners (0001).
- epoll or kqueue backends: `docs/extensions.md` (ADR-0003); A2's cause classification is the evidence for that decision.
- **Open risk, staff question 2.** Whether development tools (Go generator, Python with matplotlib, Docker Compose, the FlameGraph scripts) need approval as libraries under C-003 is unanswered (`docs/staff-questions.md`). Mitigations: none of them is linked into `bin/socks5d` or `bin/socks5ctl`; the Go module uses only the standard library, including its own histogram instead of HdrHistogram's Go port; `plot.py` isolates matplotlib so gnuplot over the same CSV can replace it; FlameGraph is fetched at image build time, never vendored, and `perf report` text output replaces it if denied. The answer is recorded in `docs/staff-questions.md` and this spec is updated.
