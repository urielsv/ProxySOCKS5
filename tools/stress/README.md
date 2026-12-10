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

## Lab

`make lab` builds one `socks5-lab` image (`PROFILE`, default `release`) and starts the Compose project: proxy, mocks, mockdns, loadgen, monitor and accesslog. SOCKS is published on `127.0.0.1:1080` only. Management stays on the proxy container's loopback; the monitor shares that network namespace and runs `socks5ctl -w 2` with `S5MP_USER` and `S5MP_PASS` from `tools/lab/lab.env`. Those credentials are lab-only.

```sh
make lab
sh tools/lab/selftest.sh
make lab-tmux          # one pane per service, plus a shell; needs tmux
make lab-down          # containers, network and volume
```

`LAB_WRAP=gdbserver` publishes gdbserver on `127.0.0.1:2345`. `LAB_WRAP=valgrind` runs the proxy under valgrind. Any other value fails before Compose starts.

The lab network is `10.56.0.0/24` and `fd56::/64`. If Compose fails creating the IPv6 subnet, IPv6 is disabled in the Docker daemon (`ipv6` in `/etc/docker/daemon.json`, or the Docker Desktop setting). Enable it there. The lab does not drop the IPv6 network to hide that.

`ulimits.nofile` is 131072. A daemon whose default hard limit is lower refuses the container; raise the daemon limit rather than the lab file.

The access log is a FIFO read by `tee` into the `accesslog` volume. `docker compose logs -f accesslog` follows it. `make lab-down` sends `SIGTERM` to the entrypoint, which forwards it to `socks5d`.
