# Stress-test method: maximum sessions and throughput degradation

Research for issue [#6](https://github.com/urielsv/ProxySOCKS5/issues/6), part of [#3](https://github.com/urielsv/ProxySOCKS5/issues/3). Requirements: FR-001, NFR-004, NFR-005, NFR-009 (also NFR-002, NFR-008, NFR-010, NFR-024).

The statement asks the report to answer two questions about stress tests: the maximum number of simultaneous connections, and how throughput degrades (`reference/course-material/20262-r0.txt`, lines 149-155; NFR-004). This document fixes how we measure both so the numbers survive scrutiny, and what we record so anyone can rerun them (NFR-005).

Every external claim links to the primary source that owns it. Line-anchored source links are pinned to the commit read on the date of this research. Values marked *observed* were read on a team member's macOS machine with `sysctl`, not taken from documentation.

## Summary of the recommended procedure

1. **Topology.** Go load generator → proxy → Go mock destination (sink, echo or source), each on its own CPU cores (ideally its own host). The proxy is built with `make release` and run with its default settings except where a test says otherwise.
2. **Reference run first.** Every load point is also run generator → destination with no proxy. A proxy run counts only if the generator and destination were not the bottleneck in the reference run ([RFC 9411 §5](https://www.rfc-editor.org/rfc/rfc9411#section-5)).
3. **Test A, maximum simultaneous sessions.** Open sessions at a fixed rate in steps (10 % of the target per step), hold each step, and keep every session alive with a small paced echo. A step passes only with zero handshake failures, zero unexpected closes, and handshake and echo p99 under fixed thresholds. The answer is the largest passing step. Run it twice: with the default max-clients of 1000 (checks FR-001 and the NFR-009 rejection behaviour) and with the cap raised to find what actually limits the implementation.
4. **Test B, throughput degradation.** Independent variable: concurrent sessions N on a roughly logarithmic grid (1 to the Test A maximum). For each N, measure aggregate goodput, the per-session throughput distribution and fairness, and the latency of a separate paced probe. Use a closed model (bulk streams under TCP flow control) for throughput and an open model (scheduled sends, latency from the intended send time) for latency, so coordinated omission cannot hide slow periods.
5. **Durations.** 10 s warm-up discarded, 60 s measured per load point, 1 s sampling, 3 repetitions per point; the headline points (500 and 1000 sessions) also get one 300 s run.
6. **Record everything** listed in [§8](#8-what-to-record-per-run-nfr-005) into `docs/report/stress/<run-id>/`, then plot the two charts from `summary.csv` with one script.

## 1. Terminology

- **Session**: one SOCKS client connection to the proxy plus its destination connection, as in `GLOSSARY.md`. One session costs the proxy two descriptors (ADR-0003).
- **Throughput** in RFC 2544 terms is the fastest rate at which the device forwards everything it is offered without loss ([RFC 2544 §26.1](https://www.rfc-editor.org/rfc/rfc2544#section-26.1), definition from [RFC 1242](https://www.rfc-editor.org/rfc/rfc1242)). TCP never loses bytes at the application layer, so for a proxy the useful quantity is **goodput**: application bytes delivered to the destination per second.
- **Traffic load profile** ([RFC 9411 §4.3.4](https://www.rfc-editor.org/rfc/rfc9411#section-4.3.4)): init, ramp up, sustain, ramp down, collection. Measurements happen only in the sustain phase, which RFC 9411 recommends to last at least 300 s, sampled at intervals under 2 s.
- **Closed model**: a new request starts only when the previous one finishes, so a slow server lowers the offered load. **Open model**: requests arrive on a schedule that does not depend on completions. Both definitions as in the [k6 documentation](https://grafana.com/docs/k6/latest/using-k6/scenarios/concepts/open-vs-closed/); the consequences for measured response times are analysed in Schroeder, Wierman and Harchol-Balter, ["Open Versus Closed: A Cautionary Tale"](https://www.usenix.org/conference/nsdi-06/open-versus-closed-cautionary-tale) (NSDI 2006).
- **Coordinated omission**: a generator that waits for each response before sending the next stops measuring exactly when the server is slow, so high percentiles come out too low. The fix used by [wrk2](https://github.com/giltene/wrk2#a-note-about-wrk2s-latency-measurement-technique) is to send at a constant planned rate and measure latency from the time the request *should* have been sent. Gil Tene explains the effect in ["How NOT to Measure Latency"](https://www.infoq.com/presentations/latency-response-time/). [HdrHistogram](http://hdrhistogram.org/) records full latency distributions without sampling loss.

## 2. Test setup common to both tests

### Topology

```
 load generator (Go)  ──SOCKS5──▶  proxy (socks5d)  ──TCP──▶  destination mock (Go)
 cores 4-7 / host A               core 2 / host B             cores 8-9 / host C
                     └────────────── reference run: generator ──▶ destination ──────────────┘
```

- The destination mocks from ADR-0012 cover every test: **sink** (reads and discards), **source** (writes an endless stream), **echo** (writes back what it reads).
- Authentication stays on (the default, ADR-0008). Every session performs method negotiation with `0x02`, RFC 1929 authentication and `CONNECT` to an IPv4 literal, so name resolution (ADR-0004) is not in the measured path. A separate, optional run with a domain name against the mock DNS measures the resolver pool.
- The proxy configuration must not change between load points except for the one setting a test varies, and the exact configuration goes into the results. [RFC 2544 §7](https://www.rfc-editor.org/rfc/rfc2544#section-7) requires both.
- The reference platform is Linux x86_64 (ADR-0011). macOS runs are for development and are labelled as such.

### Durations and repetitions

| Phase | Duration | Source |
|---|---|---|
| Init (destination and proxy up, nothing sent) | ≥ 5 s | [RFC 9411 §4.3.4](https://www.rfc-editor.org/rfc/rfc9411#section-4.3.4) |
| Ramp up / warm-up, discarded | ≥ 10 s | wrk2 uses a 10 s calibration and warns that shorter runs are not useful ([README](https://github.com/giltene/wrk2#basic-usage)) |
| Sustain, measured | 60 s per load point; 300 s for the headline points | 60 s minimum trial in [RFC 2544 §24](https://www.rfc-editor.org/rfc/rfc2544#section-24); 300 s recommended sustain in [RFC 9411 §4.3.4](https://www.rfc-editor.org/rfc/rfc9411#section-4.3.4) |
| Sampling interval | 1 s | under 2 s per [RFC 9411 §4.3.4](https://www.rfc-editor.org/rfc/rfc9411#section-4.3.4) |
| Rest between trials | ≥ 5 s, and until `TIME-WAIT` sockets drain | [RFC 2544 §23](https://www.rfc-editor.org/rfc/rfc2544#section-23) (step e) |
| Repetitions per point | 3; report the median, show min and max as error bars | team choice |

On Linux a socket stays in `TIME-WAIT` for 60 s ([`TCP_TIMEWAIT_LEN`](https://github.com/torvalds/linux/blob/007722b8211f7b34fdf21b1e6a9c32497633ea29/include/net/tcp.h#L140)). On macOS it lasts 2 × MSL, with MSL 15 s by default ([`TCPTV_MSL`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/netinet/tcp_timer.h#L175); *observed* `net.inet.tcp.msl: 15000`). Wait at least that long between trials that close many connections, or check `ss -s` until the count is back to its baseline.

## 3. Test A: maximum simultaneous sessions

### What a "held" session is

Each session completes the handshake and then stays open. Two variants answer different questions:

| Variant | Traffic per session | What it bounds | Why |
|---|---|---|---|
| **A-idle** (headline) | one 64-byte echo every 10 s, scheduled (open model) | descriptors, memory, selector cost per wake-up | The statement asks for simultaneous connections. A totally silent session proves nothing about liveness, so a sparse echo checks that every session still relays. |
| **A-active** | a paced stream of 16 KiB/s per session through the echo mock | CPU and the event loop under real relaying | Shows how far the idle number drops when sessions carry data. Report it next to A-idle, never instead of it. |

The 10 s heartbeat is far inside the 300 s relay idle timeout (NFR-008), so the proxy never closes a healthy session for idleness. At 4000 sessions it adds only 400 messages per second.

### Ramp schedule

The schedule follows [RFC 9411 §7.5](https://www.rfc-editor.org/rfc/rfc9411#section-7.5) (concurrent TCP connection capacity), adapted to steps so each level gets its own sustain window:

1. Measure the proxy's sustainable session-open rate R first: open-and-close sessions at increasing rates until handshake failures appear. RFC 9411 opens connections during the capacity ramp at 50 % of this rate, so the ramp does not turn into a connection-rate test ([§7.5.3.2](https://www.rfc-editor.org/rfc/rfc9411#section-7.5.3.2)).
2. Pick a target T (1000 for run A1, see below). Open sessions in steps of 10 % of T at a rate of R / 2. RFC 9411 also starts at 10 % of the target ([§7.5.3.2](https://www.rfc-editor.org/rfc/rfc9411#section-7.5.3.2)).
3. Hold every step for 30 s and evaluate the pass criteria over that window. Sessions from earlier steps stay open, so the population only grows.
4. After the last passing step, continue in steps of 10 % until a step fails. Then repeat the run with a 60 s hold at the last passing level to confirm it (the final determination uses full-length trials, [RFC 2544 §24](https://www.rfc-editor.org/rfc/rfc2544#section-24)).
5. Ramp down by closing all sessions with `FIN`; RFC 9411 requires all connections to close cleanly in that phase ([§7.5.3.2](https://www.rfc-editor.org/rfc/rfc9411#section-7.5.3.2)).

Session opens are scheduled (open model), and handshake latency is measured from the scheduled open time, so a stalled accept loop shows up as latency instead of as a slower ramp.

### Pass criteria for one step

RFC 9411 tolerates fewer than 0.001 % failed transactions and fewer than 0.001 % unexpected resets ([§7.5.3.3](https://www.rfc-editor.org/rfc/rfc9411#section-7.5.3.3)). At our scale (thousands of sessions) that rounds to zero, so a step passes only if all of these hold during its whole window:

| # | Criterion | Default threshold |
|---|---|---|
| P1 | Sessions established | every scheduled session reached a `0x00` reply |
| P2 | Connect failures (`ECONNREFUSED`, `ETIMEDOUT`, reset during handshake, EOF before reply) | 0 |
| P3 | Non-zero replies or method `0xFF` or auth failure | 0 |
| P4 | Established sessions closed or reset by the proxy before ramp down | 0 |
| P5 | Handshake latency p99 (scheduled open → reply received) | ≤ 1 s, a tenth of the 10 s handshake timeout (NFR-008) |
| P6 | Heartbeat echo round trip p99, from the scheduled send time | ≤ 100 ms (A-idle), ≤ 250 ms (A-active) |
| P7 | Generator validity (see [§5](#5-measuring-the-proxy-not-the-generator)) | schedule lag p99 ≤ 10 ms, no generator core above 80 % |

The thresholds are parameters of the harness. Changing one changes the headline number, so they are recorded with every run. A failing P7 makes the run invalid, not the proxy's limit.

The **maximum simultaneous sessions** is the largest step that passes P1-P6 with P7 valid. Report it with the criterion that failed at the next step and the cause (see the table below).

### Two runs, two answers

- **A1, product limits (defaults).** max-clients 1000 (NFR-009). Expected: every step up to 1000 passes, which demonstrates FR-001 (at least 500, target 1000). Steps beyond 1000 must show NFR-009's behaviour: the extra connections are accepted and closed at once. The generator counts them as "rejected by cap" (P2 with reason `closed_before_reply`), and established sessions must be unaffected (P4 = 0, P6 still passes).
- **A2, implementation ceiling.** max-clients raised (for example 60 000) and descriptor limits raised as in [§6](#6-os-tuning). This finds what really bounds the server. Classify the first failing step:

| Symptom at the failing step | Likely bound | Evidence to capture |
|---|---|---|
| `accept` stops, proxy logs `EMFILE`/`ENFILE`, new sessions time out | `RLIMIT_NOFILE` or `fs.file-max` (NFR-010) | proxy fd count (`ls /proc/<pid>/fd \| wc -l`), `/proc/sys/fs/file-nr` |
| SYNs dropped, connect timeouts in bursts, `ListenOverflows` rising | listen backlog / `somaxconn` | `nstat -az TcpExtListenOverflows TcpExtListenDrops` ([nstat(8)](https://man7.org/linux/man-pages/man8/nstat.8.html)) |
| `EADDRNOTAVAIL` on the generator or on the proxy's destination side | ephemeral ports | `ss -s`, port range |
| P5/P6 latency rises steadily with N while proxy CPU nears 100 % | event loop (`poll()` is O(n) per call, ADR-0003) | `pidstat -u`, a `perf` profile with `make profile` |
| RSS grows until the OOM killer or `ENOMEM` | memory per session | `pidstat -r` |

Descriptor budget: N sessions need about 2N descriptors in the proxy plus listeners, management sessions, the log and the wake-up pipe (ADR-0003), N in the generator and N in the destination mock. Set every process's `RLIMIT_NOFILE` to at least 2N + 64.

## 4. Test B: throughput degradation

### Independent variable and grid

Concurrent sessions N ∈ {1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, …} up to the A-idle maximum from run A2 (with max-clients raised accordingly; points above 1000 are labelled as such). The roughly logarithmic grid shows the low-N region, where per-session throughput is limited by a single stream, and the high-N region, where sessions compete.

All N sessions are opened (at R / 2, as in Test A) before the warm-up starts, so connection setup is not inside the measured window.

### Workloads (payload sizes)

RFC 2544 asks for at least five frame sizes spanning the legal range ([§9](https://www.rfc-editor.org/rfc/rfc2544#section-9)); RFC 9411 uses 1, 2, 4, 16 and 64 KB objects for its HTTP tests ([§7.6.3.2](https://www.rfc-editor.org/rfc/rfc9411#section-7.6.3.2)). Our relay is a byte stream with 4 KiB buffers per direction (NFR-024), so the interesting sizes straddle that buffer:

| Workload | Model | Payload | Mock | Measures |
|---|---|---|---|---|
| **B-bulk-down** (headline) | closed: every session reads as fast as TCP flow control allows | endless stream | source | aggregate and per-session goodput |
| **B-bulk-up** | closed | endless stream | sink | the same, client-to-destination direction |
| **B-rr-S** for S ∈ {64 B, 1 KiB, 4 KiB, 16 KiB, 64 KiB, 1 MiB} | open: each session sends S bytes on a fixed schedule and waits for the echo | S | echo | latency percentiles and transactions per second at a given offered load |

Bulk runs show "how throughput degrades": they saturate the proxy, so goodput per N is the capacity at that N. Request-response runs show what a session experiences at that N. For B-rr, set the per-session rate so the aggregate offered load is about 50 % of the B-bulk capacity measured at the same N; then raise it to 80 % and 100 % to find where latency bends upward.

### Measurements per load point

- **Aggregate goodput**: application bytes received by the mock (bulk-up) or by the generator (bulk-down) during the sustain window, divided by its length. Report in MiB/s.
- **Per-session goodput**: the same per session. Report min, p10, p50, p90 and Jain's fairness index J = (Σx)² / (N·Σx²), where J = 1 means every session got an equal share ([Jain, Chiu and Hawe](https://arxiv.org/abs/cs/9809099)). NFR-006 requires that no session starve another, and a falling J or a near-zero minimum is how it would show.
- **Latency**: a separate **probe session** runs during every bulk point and sends a 64-byte echo every 100 ms on a fixed schedule; its round trip, measured from the scheduled send time, gives p50, p90, p99, p99.9 and max. In B-rr runs every transaction is a latency sample. Use HdrHistogram and keep the full histogram, because percentiles cannot be averaged across runs.
- **Resources**: proxy CPU (user and system), RSS, descriptor count, generator and mock CPU per core, all at 1 s intervals.
- **Reference ratio**: proxied goodput divided by the reference (no-proxy) goodput at the same N and workload.

## 5. Measuring the proxy, not the generator

A load test is only valid if the system under test saturates before the test equipment. RFC 9411 requires a reference test without the device, in which the generated load must match and "reasonably exceed" the expected performance of the device, and the environment's own loss and latency are recorded ([§5](https://www.rfc-editor.org/rfc/rfc9411#section-5)).

1. **Separate CPUs.** Best: three hosts on one switch. Note that a 1 Gb/s link (125 MB/s raw) caps goodput at roughly 110 MiB/s after headers, which may sit below the proxy's CPU limit; record the link speed and say which one bound the result. On one host, pin each process to its own cores and keep the proxy off cores that handle network interrupts:
   - `taskset -c 2 ./socks5d …` for the single-threaded proxy ([taskset(1)](https://man7.org/linux/man-pages/man1/taskset.1.html)); its resolver threads (ADR-0004) may share core 3.
   - `GOMAXPROCS=4 taskset -c 4-7 ./loadgen …` for the generator and `taskset -c 8-9 ./mock …` for the mock.
   - In Docker, the same with `--cpuset-cpus` ([docker run](https://docs.docker.com/reference/cli/docker/container/run/)) or `cpuset:` in Compose.
   - On a single host all three processes share one kernel network stack, so kernel TCP work for every leg competes for the same machine. Record the topology and keep the reference run on the same host.
2. **Monitor the generator and the mock.** `pidstat -u -t -p <pids> 1` ([pidstat(1)](https://man7.org/linux/man-pages/man1/pidstat.1.html)) gives per-thread CPU every second. A load point is **invalid** if any generator or mock core averages more than 80 % over the sustain window.
3. **Schedule lag.** The generator records, for every scheduled event (session open, heartbeat, probe, request), how late it actually happened. A load point is invalid if lag p99 exceeds 10 ms, because then the generator, not the proxy, set the pace.
4. **Reference run at every point.** Same generator, same N, same workload, connected straight to the mock. Proxy results are valid only where the reference goodput is clearly higher than the proxied goodput (team threshold: at least 1.5×). If they are about equal, the bottleneck is the generator, the mock or the link.
5. **Measure in the mock, not only in the generator.** Bytes counted at the receiving end are what the proxy actually delivered.
6. **Same build every time.** `make release` (ADR-0016), operational log level `warn` (NFR-021); access logging left at its default and recorded. Sanitizer and debug builds are for NFR-016, never for reported numbers.

## 6. OS tuning

Limits on any of the three processes can cap the result before the proxy does. Check them before every run and record them.

### What matters and why

| Limit | Effect on the test | Source |
|---|---|---|
| `RLIMIT_NOFILE` (`ulimit -n`) | one more than the highest descriptor a process may open; beyond it calls fail with `EMFILE` | [getrlimit(2)](https://man7.org/linux/man-pages/man2/getrlimit.2.html) |
| `fs.nr_open` | ceiling for the hard `RLIMIT_NOFILE`; raising the hard limit above it fails with `EPERM`; default 1 048 576 | [getrlimit(2)](https://man7.org/linux/man-pages/man2/getrlimit.2.html), [fs sysctl](https://docs.kernel.org/admin-guide/sysctl/fs.html#nr-open) |
| `fs.file-max` | system-wide file handle limit; the kernel logs `VFS: file-max limit <n> reached` when hit | [fs sysctl](https://docs.kernel.org/admin-guide/sysctl/fs.html#file-max-file-nr) |
| `net.core.somaxconn` | caps the `listen()` backlog silently; default 4096 since Linux 5.4, 128 before | [listen(2)](https://man7.org/linux/man-pages/man2/listen.2.html) |
| `net.ipv4.tcp_max_syn_backlog` | queue of half-open connections; ignored when syncookies are on | [listen(2)](https://man7.org/linux/man-pages/man2/listen.2.html), [tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html) |
| `net.ipv4.ip_local_port_range` | ephemeral ports for `connect()`; default 32768-60999 (28 232 ports) | [ip-sysctl](https://docs.kernel.org/networking/ip-sysctl.html#ip-variables) |
| `net.ipv4.tcp_tw_reuse` | reuse of `TIME-WAIT` sockets for new outgoing connections: 0 off, 1 global, 2 loopback only; default 2; the kernel docs say not to change it without expert advice | [ip-sysctl](https://docs.kernel.org/networking/ip-sysctl.html) |
| `kern.maxfiles`, `kern.maxfilesperproc` (macOS) | system and per-process descriptor limits | [`kern_sysctl.c`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/kern_sysctl.c#L2355), [`kern_resource.c`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/kern_resource.c#L167-L173) |
| `kern.ipc.somaxconn` (macOS) | caps the `listen()` backlog; `SOMAXCONN` is 128 | [`uipc_socket.c`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/uipc_socket.c#L905-L913), [`socket.h`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/sys/socket.h#L597) |
| `net.inet.ip.portrange.first` / `.last` (macOS) | ephemeral ports; default 49152-65535 (16 384 ports) | [`in_pcb.c`](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/netinet/in_pcb.c#L183-L184) |

Notes:

- The tcp(7) page still lists `tcp_tw_reuse` as a disabled boolean; the kernel's ip-sysctl document, which ships with the kernel, describes the three values and the default of 2. Trust ip-sysctl and record the actual value.
- The proxy's own `listen()` backlog must be large enough for the ramp burst; wrk's authors give the same advice for their benchmarks ([wrk README](https://github.com/wg/wrk#benchmarking-tips)). Whatever we pass, the kernel caps it at `somaxconn`.
- Ephemeral ports are consumed on two legs: generator → proxy and proxy → destination. Each leg needs one local port per session for a given destination address and port, so 28 232 ports on Linux and 16 384 on macOS are an upper bound on sessions per destination unless the range is widened or the mock listens on several ports. Long-held sessions (Test A, Test B) do not churn ports. Only the rate test in Test A step 1 and repeated trials create `TIME-WAIT` sockets, which is why trials wait for them to drain instead of enabling global `tcp_tw_reuse`.
- The proxy raises its soft `RLIMIT_NOFILE` itself at startup and warns when it cannot (NFR-009). The hard limit still has to be raised by the shell or the container.

### Linux (reference)

Inspect, then raise for the session of the test (values sized for up to about 30 000 sessions):

```sh
# inspect and record
ulimit -Sn; ulimit -Hn
cat /proc/sys/fs/file-max /proc/sys/fs/nr_open /proc/sys/fs/file-nr
sysctl net.core.somaxconn net.ipv4.tcp_max_syn_backlog net.ipv4.ip_local_port_range \
       net.ipv4.tcp_tw_reuse net.ipv4.tcp_syncookies net.ipv4.tcp_rmem net.ipv4.tcp_wmem

# raise (root); not persistent across reboots
sudo sysctl -w fs.file-max=2097152
sudo sysctl -w net.core.somaxconn=8192
sudo sysctl -w net.ipv4.tcp_max_syn_backlog=8192
sudo sysctl -w net.ipv4.ip_local_port_range="15000 64999"
# leave net.ipv4.tcp_tw_reuse at its default (2, loopback only)

# per shell, before starting each process (soft must not exceed hard)
ulimit -Hn 131072 && ulimit -Sn 131072      # raising the hard limit needs root or CAP_SYS_RESOURCE
# or for an already running process
sudo prlimit --pid "$PID" --nofile=131072:131072
```

[prlimit(1)](https://man7.org/linux/man-pages/man1/prlimit.1.html) changes the limits of a running process. Raising the hard limit needs `CAP_SYS_RESOURCE` and cannot exceed `fs.nr_open` ([getrlimit(2)](https://man7.org/linux/man-pages/man2/getrlimit.2.html)). The start port 15000 stays above `ip_unprivileged_port_start` (1024), as ip-sysctl requires, and the two ends have different parity as it recommends ([ip-sysctl](https://docs.kernel.org/networking/ip-sysctl.html#ip-variables)).

### macOS (development only)

*Observed* defaults on a current macOS machine: `kern.maxfiles` 184320, `kern.maxfilesperproc` 92160, `kern.ipc.somaxconn` 128, ports 49152-65535, `launchctl limit maxfiles` 256 soft / unlimited hard.

```sh
# inspect and record
ulimit -Sn; ulimit -Hn; launchctl limit maxfiles
sysctl kern.maxfiles kern.maxfilesperproc kern.ipc.somaxconn \
       net.inet.ip.portrange.first net.inet.ip.portrange.last net.inet.tcp.msl

# raise (root); reset at reboot
sudo sysctl -w kern.maxfiles=524288
sudo sysctl -w kern.maxfilesperproc=262144
sudo sysctl -w kern.ipc.somaxconn=8192
sudo sysctl -w net.inet.ip.portrange.first=16384

# per shell; the effective limit is also capped by kern.maxfilesperproc
ulimit -Sn 131072
```

The default `somaxconn` of 128 is the setting most likely to distort a macOS ramp: a burst larger than the backlog is dropped by the kernel and looks like a proxy failure.

### Docker (the lab, ADR-0016)

Network sysctls (`net.*`) are namespaced and can be set per container, except with `--network=host`; sysctls that are not namespaced, such as `fs.file-max` and `fs.nr_open`, must be set on the host ([docker run, "--sysctl"](https://docs.docker.com/reference/cli/docker/container/run/)). On macOS, the "host" is Docker Desktop's Linux VM.

```sh
docker run --ulimit nofile=131072:131072 \
  --sysctl net.core.somaxconn=8192 \
  --sysctl net.ipv4.ip_local_port_range="15000 64999" \
  --sysctl net.ipv4.tcp_max_syn_backlog=8192 \
  --cpuset-cpus 2-3 socks5d:release
```

Compose equivalent per service ([`ulimits`](https://docs.docker.com/reference/compose-file/services/#ulimits), [`sysctls`](https://docs.docker.com/reference/compose-file/services/#sysctls)):

```yaml
services:
  proxy:
    cpuset: "2-3"
    ulimits:
      nofile: { soft: 131072, hard: 131072 }
    sysctls:
      net.core.somaxconn: 8192
      net.ipv4.tcp_max_syn_backlog: 8192
      net.ipv4.ip_local_port_range: "15000 64999"
```

Apply the same `ulimits` and port range to the generator and mock services: the generator opens N connections and the mock accepts N. A Docker bridge adds veth and NAT processing on every packet; the reference run goes through the same network, so the reference ratio absorbs it, but absolute numbers from the lab on Docker Desktop are not reference numbers (ADR-0011).

## 7. Tools that can drive SOCKS5 load

| Tool | SOCKS5 mechanism | Load model | Concurrency | Latency quality | Fit for us |
|---|---|---|---|---|---|
| **wrk2** + proxychains-ng | `LD_PRELOAD` hook of `connect()` | open (constant rate `-R`) | thousands of connections | HdrHistogram, corrected for coordinated omission ([README](https://github.com/giltene/wrk2)) | Cross-check only. proxychains turns each non-blocking socket into a blocking one for the whole SOCKS handshake ([`libproxychains.c` L784-L795](https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/libproxychains.c#L784-L795)), so wrk2's event-loop threads serialize connection setup, and the handshake time is hidden inside `connect()`. Needs an HTTP mock. |
| **wrk** + proxychains-ng | same | closed | same | coordinated omission present ([wrk2 README](https://github.com/giltene/wrk2#a-note-about-wrk2s-latency-measurement-technique)) | Not recommended. |
| **h2load** + proxychains-ng | same | `-r` sets a connection creation rate; requests per connection are closed-loop | `-c` clients ([h2load(1)](https://nghttp2.org/documentation/h2load.1.html)) | per-request stats | HTTP/1.1 via `--h1`. Same proxychains caveat. Adds nothing over wrk2 for a byte-stream proxy. |
| **iperf3** + proxychains-ng | same | closed bulk streams | `-P` up to 128 streams ([`MAX_STREAMS`](https://github.com/esnet/iperf/blob/c8c980d535d5ca4f1a547891d6a2eebf0e9ec98d/src/iperf.h#L476), [invoking](https://software.es.net/iperf/invoking.html)) | none for request latency | Good cross-check for B-bulk at N ≤ 128: well-known throughput numbers. Also opens a control connection through the proxy. |
| **vegeta** | Go `net/http` proxy from environment ([`attack.go` L87](https://github.com/tsenart/vegeta/blob/a5dcbf48acd83383d3687c3634ce067a54b06983/lib/attack.go#L87)); the transport accepts `socks5` and `socks5h` proxy URLs ([`transport.go`](https://github.com/golang/go/blob/146327d7b3b7d696269e8754eb2d890eb9596fe2/src/net/http/transport.go#L121-L123)) | open (`-rate`) | workers grow as needed | full latency distribution | Cross-check for latency at a fixed rate. HTTP only; connection reuse hides session setup. |
| **k6** | same mechanism, `http.ProxyFromEnvironment` in its runner ([`runner.go` L206](https://github.com/grafana/k6/blob/9ef3a72591c74af04a930f83e3b12cfa0f09841d/internal/js/runner.go#L206)) | open or closed by executor ([docs](https://grafana.com/docs/k6/latest/using-k6/scenarios/concepts/open-vs-closed/)) | VUs, JavaScript per iteration | percentiles | Heavier per VU; HTTP only. Not needed. |
| **curl** `-x socks5h://` | native | one transfer per process | low | per-transfer timings | Functional smoke checks only. |
| **Our Go generator** (`tools/`, ADR-0012) | native SOCKS5 and RFC 1929, written in the tool | open schedule for opens, heartbeats, probes and requests; closed bulk | tens of thousands of goroutines | HdrHistogram, latency from scheduled time, separate timings for TCP connect, method negotiation, authentication and reply | **Primary tool.** The only option that holds raw byte-stream sessions open, separates handshake phases, counts every reply code and close reason (FR-007), and writes the schema in §8. |

proxychains-ng only works with dynamically linked programs ([README](https://github.com/rofl0r/proxychains-ng#readme)), so it cannot wrap Go tools; vegeta and k6 use their native proxy support instead.

Recommendations for the Go generator:

- Implement the SOCKS5 client inside the generator instead of using `golang.org/x/net/proxy` ([package docs](https://pkg.go.dev/golang.org/x/net/proxy)). The client side is small, and only our own code can timestamp each handshake phase and report the exact reply code. It also avoids one more dependency while `docs/staff-questions.md` question 2 (approval for development tools) is open.
- Validate it once against wrk2 + proxychains (latency at a fixed rate, N ∈ {100, 500}) and iperf3 + proxychains (bulk, N ∈ {1, 10, 100}). Put the comparison in the report; agreement within 10 % on goodput gives the reader a reason to trust our generator.

## 8. What to record per run (NFR-005)

Every run writes one directory, `docs/report/stress/<run-id>/`, where `<run-id>` is `YYYYMMDDTHHMMSSZ-<test>-<short-commit>` (for example `20261012T141500Z-A2-3f2c1ab`). [RFC 2544 §7](https://www.rfc-editor.org/rfc/rfc2544#section-7) requires the software version and exact device configuration in the report; [RFC 9411 §6.1](https://www.rfc-editor.org/rfc/rfc9411#section-6.1) adds the date and time, hardware, used CPU cores and RAM, pinning, and OS name and version.

| File | Content |
|---|---|
| `env.json` | the environment, captured automatically by the harness |
| `params.json` | the test parameters and pass thresholds |
| `summary.csv` | one row per load point and repetition |
| `timeseries.csv` | one row per second per load point (for drill-down, not for the charts) |
| `hist/<point>-<rep>-<metric>.hgrm` | HdrHistogram percentile output per latency metric |
| `proxy.log` | the proxy's stderr at `warn` |
| `README.md` | one paragraph: who ran it, why, anything unusual |

### `env.json`

```json
{
  "run_id": "20261012T141500Z-A2-3f2c1ab",
  "started_utc": "2026-10-12T14:15:00Z",
  "operator": "github-handle",
  "git": { "commit": "3f2c1ab…", "dirty": false, "branch": "main" },
  "proxy": {
    "build_profile": "release",
    "cflags": "-std=c11 -pedantic -O2 …",
    "compiler": "gcc (Ubuntu 13.2.0) 13.2.0",
    "settings": { "max_clients": 60000, "io_buffer_bytes": 4096, "auth_required": true,
                  "handshake_timeout_s": 10, "connect_timeout_s": 5, "relay_idle_timeout_s": 300,
                  "log_level": "warn", "access_log": "default" },
    "rlimit_nofile": { "soft": 131072, "hard": 131072 },
    "cpuset": "2-3"
  },
  "generator": { "version": "3f2c1ab", "go": "go1.23.2", "gomaxprocs": 4, "cpuset": "4-7",
                 "rlimit_nofile": { "soft": 131072, "hard": 131072 } },
  "mock": { "kind": "source", "version": "3f2c1ab", "cpuset": "8-9",
            "rlimit_nofile": { "soft": 131072, "hard": 131072 } },
  "host": {
    "os": "Linux", "kernel": "6.8.0-45-generic", "distro": "Ubuntu 24.04.1 LTS",
    "cpu_model": "AMD Ryzen 7 5800X", "cores_physical": 8, "threads": 16,
    "cpu_governor": "performance", "smt": true, "ram_bytes": 34359738368,
    "virtualization": "none"
  },
  "topology": { "kind": "single-host", "link": "loopback", "mtu": 65536,
                "container": { "runtime": "docker 27.3.1", "network": "bridge" } },
  "sysctl": {
    "fs.file-max": 2097152, "fs.nr_open": 1048576,
    "net.core.somaxconn": 8192, "net.ipv4.tcp_max_syn_backlog": 8192,
    "net.ipv4.ip_local_port_range": "15000 64999", "net.ipv4.tcp_tw_reuse": 2,
    "net.ipv4.tcp_syncookies": 1, "net.ipv4.tcp_rmem": "4096 131072 6291456",
    "net.ipv4.tcp_wmem": "4096 16384 4194304"
  }
}
```

On macOS the `sysctl` block holds `kern.maxfiles`, `kern.maxfilesperproc`, `kern.ipc.somaxconn`, `net.inet.ip.portrange.first`, `net.inet.ip.portrange.last` and `net.inet.tcp.msl` instead. The harness reads every value from the running system (`uname -a`, `/etc/os-release`, `lscpu`, `/proc/<pid>/limits`, `sysctl`) rather than trusting what was requested.

### `params.json`

```json
{
  "test": "A2",
  "variant": "A-idle",
  "target_sessions": 4000,
  "step_sessions": 400,
  "open_rate_per_s": 250,
  "step_hold_s": 30,
  "warmup_s": 10,
  "sustain_s": 60,
  "sample_interval_s": 1,
  "repetitions": 3,
  "workload": { "kind": "heartbeat", "payload_bytes": 64, "interval_ms": 10000 },
  "destination": { "atyp": "ipv4", "address": "10.0.0.3", "ports": [9000, 9001] },
  "thresholds": { "handshake_p99_ms": 1000, "echo_p99_ms": 100,
                  "generator_core_max_pct": 80, "schedule_lag_p99_ms": 10,
                  "reference_ratio_min": 1.5 }
}
```

### `summary.csv`

One row per load point and repetition. Times in microseconds, rates in bytes per second, so no column needs a unit conversion.

```csv
run_id,test,variant,workload,payload_bytes,rep,proxied,sessions_target,sessions_established_min,sessions_established_avg,opens_attempted,fail_connect,fail_method,fail_auth,fail_reply_01,fail_reply_03,fail_reply_04,fail_reply_05,fail_other_reply,rejected_by_cap,closed_unexpected,goodput_bps,per_session_bps_min,per_session_bps_p10,per_session_bps_p50,per_session_bps_p90,jain_index,handshake_us_p50,handshake_us_p99,handshake_us_max,latency_us_p50,latency_us_p90,latency_us_p99,latency_us_p999,latency_us_max,proxy_cpu_pct,proxy_rss_bytes,proxy_fds,gen_core_max_pct,mock_core_max_pct,schedule_lag_us_p99,listen_overflows,timewait_sockets,reference_goodput_bps,reference_ratio,pass,valid,notes
```

Column meanings that are not obvious:

- `proxied`: `true` for runs through the proxy, `false` for the reference run with the same parameters.
- `fail_*`: counts by handshake phase and reply code (FR-007), so a failure is never just "error".
- `rejected_by_cap`: connections closed by the proxy before any reply while above max-clients (NFR-009).
- `latency_us_*`: heartbeat round trip (Test A), probe round trip (B-bulk) or transaction round trip (B-rr), always measured from the scheduled send time.
- `pass`: the step met P1-P6. `valid`: P7 and the reference ratio held. A row with `valid=false` is kept for the record but never plotted.
- `notes`: the first failing criterion and its classified cause from §3, for example `P5;event-loop`.

## 9. The two report charts

Both charts are generated by one script, `tools/stress/plot.py`, from the `summary.csv` files of the runs named in the report, and written as SVG and PNG to `docs/report/stress/`. Only rows with `valid=true` are plotted; each point is the median of the repetitions, with error bars from min to max. Python follows ADR-0012; if matplotlib is not approved under staff question 2, gnuplot over the same CSV produces the same charts.

**Chart 1: maximum simultaneous sessions** (from run A2, A-idle and A-active).

- x: target concurrent sessions per step.
- Left y: sessions established (achieved) and failed sessions per step, as bars or a stepped line.
- Right y: handshake p99 and heartbeat p99, log scale, with the P5 and P6 thresholds as horizontal dashed lines.
- Vertical lines at 500 (FR-001 minimum), 1000 (team target and default max-clients) and the measured maximum, annotated with the cause of the first failing step.
- A one-line caption with the key environment data: CPU, kernel, `RLIMIT_NOFILE`, max-clients, topology.

**Chart 2: throughput degradation as sessions grow** (from Test B).

- x: concurrent sessions N, log scale.
- Top panel, y: aggregate goodput (MiB/s), one line per workload (B-bulk-down, B-bulk-up), plus the reference run as a dashed line of the same colour. The gap between them is the proxy's cost.
- Bottom panel, y: per-session goodput p50 with a p10-p90 band, log scale, and Jain's index on a secondary axis. This panel shows whether degradation is shared fairly (NFR-006).
- An optional third panel or a separate figure: probe latency p50/p99/p99.9 against N, which shows where latency bends upward.

RFC 2544 asks for throughput to be reported as a graph with the theoretical limit drawn as a separate line ([§26.1](https://www.rfc-editor.org/rfc/rfc2544#section-26.1)); in our charts the reference run plays that role.

## 10. Open points for the team

- Pass thresholds (P5 1 s, P6 100 ms, 80 % generator core, 1.5× reference ratio) are proposals. Agree on them before the first recorded run, because they define the headline number.
- Whether the final numbers come from three hosts or from one pinned host depends on the hardware we have. Either is valid if it is recorded and the reference ratio holds.
- Staff question 2 (development tools as libraries) decides whether the generator may use HdrHistogram's Go port and whether the plot script may use matplotlib.
- An epoll/kqueue backend is already in `docs/extensions.md`; Test A2's classification table tells us whether the `poll()` loop is the bound that would justify it.
