# Stress tests

`run.sh` runs the two report tests of spec 0006 (NFR-004, NFR-025) and writes each run to `docs/report/stress/<run-id>/`, with `<run-id>` = `YYYYMMDDTHHMMSSZ-<test>-<short-commit>`. The method and its sources are in research #6 (issue #6; the write-up is on the `research/stress-test-method` branch).

```sh
RUN_PURPOSE="first A1 on the reference host" tools/stress/run.sh A1
```

| Test | What it measures | Needs |
|---|---|---|
| `A0` | Sustainable session-open rate R: `loadgen -mode churn` over `RATES` | — |
| `A1` | Defaults: steps of 100 up to 1200; above max-clients 1000 the extra sessions must be rejected by the cap | A0 (else `OPEN_RATE`) |
| `A2` | Implementation ceiling: max-clients 65535, steps continue until one fails, then the last passing level is held 60 s (`-confirm` variant) | A0 |
| `B-bulk-down`, `B-bulk-up` | Goodput against N = 1 … 1000, extended up to the latest A2 maximum; 500 and 1000 run 300 s | A2 for the extension |
| `B-rr` | Echo latency for 64 B … 1 MiB at 50 %, 80 % and 100 % of the B-bulk-down capacity at the same N | B-bulk-down, or `RR_CAPACITY` in MiB/s |

A1 and A2 run two variants: `idle` (64 B echo every 10 s) and `active` (1 KiB every 62.5 ms). Every point runs `REPS` times (3) through `loadgen -direct` first and then through the proxy, so `summary.csv` holds the reference row next to the proxied one. `tools/stress/plot.py` turns the A2 and B-bulk runs into the report charts.

## What a run does

1. Preflight. It refuses to start when the tree has uncommitted changes outside `docs/report/stress/`, when the host has fewer CPUs than the pinning plan (`PROXY_CPUS=2-3`, `GEN_CPUS=4-7`, `MOCK_CPUS=8-9`, so 10) or no `taskset`, or when `ulimit -n` cannot reach 2 · `MAX_SESSIONS` + 64.
2. `make release` and `go build` of `loadgen` and `mocks` into `build/tools/`.
3. Starts the mocks and `socks5d` on loopback, pinned. The SOCKS user `stress` and the admin get random passwords for this run only. They live in the environment (`LOADGEN_PASS`, `S5MP_PASS`) and in the proxy's argv, which the proxy wipes, and never reach the run directory.
4. `socks5ctl SET` sets only `log-level warn`, `allow-loopback on` (the mocks are on loopback) and the max-clients the test varies. Then `SETTINGS > settings.txt` and `loadgen env > env.json`.
5. Runs the reference pass and then the proxied pass of each point set. Between passes, repetitions and bulk, rr or churn points it waits at least 5 s and until the TIME-WAIT count is back within 1 % of its value at start, for at most 120 s.
6. On exit, failure or Ctrl-C: `SIGTERM` to the proxy, a 10 s wait, then the mocks are stopped and `README.md` is written with the proxy's exit status and each loadgen pass's exit code. Partial results stay.

Every parameter in `params/<test>.env` can be overridden from the environment, for example a short trial:

```sh
ALLOW_UNPINNED=1 TARGET=200 STEP=100 STEP_HOLD=3s REPS=1 tools/stress/run.sh A1
```

| Override | Effect |
|---|---|
| `ALLOW_UNPINNED=1` | Run without CPU pinning; recorded in `env.json` and `README.md` |
| `ALLOW_DIRTY=1` | Run from a tree with uncommitted changes; recorded the same way |
| `OPEN_RATE` | Skip the A0 lookup and ramp at this many sessions per second |
| `RR_CAPACITY` | B-rr capacity in MiB/s instead of the latest B-bulk-down run |
| `RUN_PURPOSE` | Goes into `README.md` |
| `LOADGEN_FLAGS` | Extra `loadgen run` flags for every pass, for example `-lag-p99 50ms`; loadgen records the thresholds in `params.json` |
| `REST`, `LEVEL_REST` | loadgen's minimum pause between repetitions and between points (5 s). macOS has no TIME-WAIT count for loadgen, so a longer pause stands in for the drain |

On macOS the runner never pins. It labels the run `development` (`env.json` `overrides` and the `README.md` topology), because the reference platform is Linux (ADR-0011). Only Linux runs on the reference host go into the report.

## Linux tuning (reference host)

Record the values before a run and raise them for the session (research #6 §6):

```sh
ulimit -Sn; ulimit -Hn
cat /proc/sys/fs/file-max /proc/sys/fs/nr_open /proc/sys/fs/file-nr
sysctl net.core.somaxconn net.ipv4.tcp_max_syn_backlog net.ipv4.ip_local_port_range \
       net.ipv4.tcp_tw_reuse net.ipv4.tcp_syncookies net.ipv4.tcp_rmem net.ipv4.tcp_wmem

sudo sysctl -w fs.file-max=2097152
sudo sysctl -w net.core.somaxconn=8192
sudo sysctl -w net.ipv4.tcp_max_syn_backlog=8192
sudo sysctl -w net.ipv4.ip_local_port_range="15000 64999"
# leave net.ipv4.tcp_tw_reuse at its default (2, loopback only)
ulimit -Hn 131072 && ulimit -Sn 131072      # the hard limit needs root or CAP_SYS_RESOURCE
```

`loadgen env` records the sysctls in `env.json` either way. The generator spreads sessions over `SRC_ADDRS` (127.0.0.1–4 on Linux), so the generator-to-proxy leg is not capped by one address's ephemeral ports. The mocks listen on several ports (`ECHO_PORTS`, `SINK_PORTS`, `SOURCE_PORTS`) for the proxy-to-destination leg.

## macOS tuning (development only)

```sh
ulimit -Sn; ulimit -Hn; launchctl limit maxfiles
sysctl kern.maxfiles kern.maxfilesperproc kern.ipc.somaxconn \
       net.inet.ip.portrange.first net.inet.ip.portrange.last net.inet.tcp.msl

sudo sysctl -w kern.maxfiles=524288
sudo sysctl -w kern.maxfilesperproc=262144
sudo sysctl -w kern.ipc.somaxconn=8192
sudo sysctl -w net.inet.ip.portrange.first=16384
ulimit -Sn 131072
```

The default `kern.ipc.somaxconn` of 128 drops ramp bursts in the kernel, and that looks like a proxy failure. Raise it before any run larger than a few hundred sessions. Only 127.0.0.1 is configured on macOS loopback, so `SRC_ADDRS` is a single address there, which caps a run at about 16 000 sessions per destination.

## Cross-checks by hand

Research #6 §7 asks to validate the generator once against established tools, through `proxychains-ng` (dynamically linked tools only). Run them against a proxy started as `run.sh` does, with `allow-loopback on`, and put the comparison in the report. Agreement within 10 % on goodput is the target.

```sh
# proxychains.conf: strict_chain, proxy_dns off, [ProxyList] socks5 127.0.0.1 21080 stress <password>

# Latency at a fixed rate, N = 100 and 500, against an HTTP server on loopback:
proxychains4 -f proxychains.conf wrk2 -t4 -c100 -d60s -R2000 --latency http://127.0.0.1:8000/

# Bulk goodput, N = 1, 10 and 100, against `iperf3 -s` on loopback:
proxychains4 -f proxychains.conf iperf3 -c 127.0.0.1 -P 10 -t 60       # client to server
proxychains4 -f proxychains.conf iperf3 -c 127.0.0.1 -P 10 -t 60 -R    # server to client
```

proxychains makes the SOCKS handshake blocking inside `connect()`, so wrk2's handshake times are hidden and its numbers are a cross-check only. iperf3 also opens a control connection through the proxy, and its `-P` stops at 128 streams.

## Docker Compose lab

```sh
make lab
sh tools/lab/selftest.sh
make lab-tmux
make lab-down
```

The lab uses one image and an isolated IPv4/IPv6 network (ADR-0016, NFR-022).
SOCKS is published on host `127.0.0.1:1080`. Administration stays on the
proxy container's loopback and the monitor joins its network namespace.
The proxy uses the mock DNS zone in `tools/lab/zone.txt`. The access log
goes through a FIFO to `tee`, and the `accesslog` service tails the file.
See logs without tmux with `docker compose logs -f`.

Set `LAB_SESSIONS`, `LAB_RATE` or `LAB_INTERVAL` in the environment to adjust
the persistent echo workload. `make lab PROFILE=asan` builds the sanitizer
profile. `LAB_WRAP=valgrind` runs the proxy under Valgrind. For
`make lab PROFILE=debug LAB_WRAP=gdbserver`, attach a debugger to
`127.0.0.1:2345` from a second terminal and continue the inferior so Compose's
readiness check can complete. The lab uses the demo credentials in
`tools/lab/lab.env`.

See [profiling](../profile/README.md) for the on-demand profile service.

## Report measurements (0006/T13)

`tools/stress/timeboxed.sh` runs the six tests in order with three repetitions and shortened holds, grids and windows, so the whole sequence takes about 50 minutes. It is sized for a host without tuning, and it resumes from a named test (`tools/stress/timeboxed.sh B-bulk-down`). The recorded runs in `docs/report/stress/` come from it.

For the full-length method, run this sequence from a clean checkout on the reference Linux host after applying the tuning above.
Keep the same release revision and the default three repetitions throughout;
A1 and A2 read the latest A0 rate, the bulk grid reads the latest A2 capacity,
and B-rr reads the bulk capacity.

```sh
for workload in A0 A1 A2 B-bulk-down B-bulk-up B-rr; do
    REPS=3 sh tools/stress/run.sh "$workload" || exit
done
python3 tools/stress/plot.py "$a2_run" "$bulk_down_run" "$bulk_up_run"
```

Set the three chart arguments to the corresponding run directories produced
under `docs/report/stress/`. Curate the six run directories and the two charts.
Record the measured A2 maximum, its `notes` cause class and the ratios to the
direct references for spec 0007. Use the same A2 cause class as the evidence
for the epoll/kqueue entry in `docs/extensions.md`.
