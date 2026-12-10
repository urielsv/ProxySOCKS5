# Stress, lab and profiling: design

## Modules touched

Nothing under `src/` changes. Everything is new under `tools/`, plus `compose.yaml`, `Dockerfile` and `.dockerignore` at the root, three Makefile targets, and one job in `.github/workflows/tooling.yml`.

```
tools/
├── go.mod                    module github.com/urielsv/ProxySOCKS5/tools, go 1.22, no requires
├── internal/
│   ├── hdr/                  log-linear histogram, .hgrm writer
│   ├── socks5c/              SOCKS5 client with phase timestamps and outcome classes
│   ├── sched/                open-model schedule, lag recording
│   ├── payload/              echo frame encode/verify, source pattern
│   ├── hostinfo/             rlimit, CPU affinity and load, /proc samplers, env capture
│   └── results/              run id, params.json, summary.csv, timeseries.csv, hist/
├── loadgen/                  main: subcommands run, probe, env
├── mocks/                    main: echo, sink, source, slow, reset, stats
├── mockdns/                  main: zone file, RFC 1035 wire format, UDP server
├── stress/
│   ├── run.sh, lib.sh        Test A and Test B runners (POSIX sh)
│   ├── params/*.env          one parameter file per test
│   ├── plot.py, plot_test.py, requirements.txt
│   ├── smoke.sh              owned by 0001/T6, uses loadgen and mocks
│   └── README.md             procedure, tuning, manual cross-checks
├── lab/
│   ├── proxy-entry.sh        seeds users, applies LAB_WRAP, pipes stdout to the access log
│   ├── lab.env               lab-only credentials and loadgen knobs
│   ├── zone.txt              mock DNS zone for the lab
│   ├── selftest.sh           scenario checks (criterion 47)
│   └── tmux.sh               lab-tmux layout
└── profile/
    ├── common.sh             run id, proxy start/stop, workload, tool checks
    ├── perf.sh, massif.sh, callgrind.sh, heaptrack.sh
    └── README.md
```

The Go code follows `gofmt` and `go vet`; packages under `internal/` are the seams with unit tests, and the three `main` packages only parse flags and wire them. The seams sit where a fake can replace the network: `socks5c` runs over any `net.Conn`, `hdr` and `payload` are pure, `hostinfo` reads files through a root path so tests feed it fixture `/proc` trees.

### `internal/hdr`

Own implementation (staff question 2): HdrHistogram's bucket layout, with 2048 sub-buckets (3 significant digits) per power of two, values in nanoseconds from 1 µs to 1 h. About 45 000 `uint64` counters, 360 KB per histogram.

```go
type Histogram struct { /* lowest, highest, subBucketBits, counts []uint64, max, total atomically updated */ }

func New(lowest, highest int64, sigFigs int) *Histogram
func (h *Histogram) Record(v int64)                 // lock-free (atomic.AddUint64); v > highest clamps and still updates Max
func (h *Histogram) Merge(o *Histogram)
func (h *Histogram) Reset()
func (h *Histogram) Count() uint64
func (h *Histogram) Max() int64
func (h *Histogram) ValueAtPercentile(p float64) int64  // p in [0,100]
func (h *Histogram) WriteHgrm(w io.Writer, unitDivisor float64) error // "Value Percentile TotalCount 1/(1-Percentile)" rows, HdrHistogram format

// Recorder gives one interval histogram per second and a cumulative window.
type Recorder struct { /* active atomic.Pointer[Histogram], window *Histogram */ }
func NewRecorder() *Recorder
func (r *Recorder) Record(v int64)
func (r *Recorder) Rotate() *Histogram   // swaps in a fresh interval histogram, merges the old one into the window, returns it
func (r *Recorder) Window() *Histogram
func (r *Recorder) ResetWindow()         // at the end of warm-up and between points
```

A record that loads the old pointer just before `Rotate` lands in the previous second; the window stays exact.

### `internal/socks5c`

```go
type Dest struct {
    ATYP byte       // 0x01, 0x03, 0x04
    Host string     // literal or name; sent as given
    Port uint16
}

type Outcome int
const (
    OK Outcome = iota
    FailConnect       // dial error; RST/EOF after sending the greeting with ≥1 byte of selection missing
    RejectedByCap     // zero bytes after connect, when the caller set ExpectCap
    FailMethod        // 0xFF or malformed selection
    FailAuth          // non-zero RFC 1929 status or malformed status
    FailReply         // non-zero reply; Result.Reply holds the code
    FailOther         // malformed reply, timeout of our own handshake deadline
)

type Timings struct{ Scheduled, Connected, Method, Auth, Reply time.Time }

type Result struct {
    Outcome Outcome
    Reply   byte
    Bound   netip.AddrPort  // zero for ATYP 0x03 BND
    Err     error
    T       Timings
}

type Config struct {
    Proxy     string          // "" = direct mode (criterion 15)
    User, Pass string         // from LOADGEN_USER / LOADGEN_PASS; Pass never formatted (String() hides it)
    Methods   []byte          // default {0x02}
    Timeout   time.Duration   // whole handshake; default 15 s (> proxy's 10 s handshake timeout)
    LocalAddr *net.TCPAddr    // for -src spreading
    ExpectCap bool
}

func Dial(ctx context.Context, cfg *Config, dst Dest, scheduled time.Time) (net.Conn, Result)
func Handshake(c net.Conn, cfg *Config, dst Dest, r *Result) // used by Dial and by tests over net.Pipe
```

`Handshake` reads with `io.ReadFull` for fixed parts and then the variable `BND.ADDR`, so split replies are handled by construction. Any bytes after the reply stay in the connection for the workload. The zero-byte rule (`RejectedByCap` vs `FailConnect`) is decided from a byte counter on the first read.

### `internal/sched`

```go
type Schedule struct {
    Start    time.Time
    Phase    time.Duration // per session, uniform in [0, Interval), seeded
    Interval time.Duration
}
func (s Schedule) At(k int64) time.Time

// SleepUntil returns the lag (actual − t, ≥ 0) and false if ctx ended first.
func SleepUntil(ctx context.Context, t time.Time) (time.Duration, bool)
```

Lag of every scheduled event (open, heartbeat, probe, transaction) goes into one `hdr.Recorder` named `schedule_lag`. The open scheduler is one goroutine issuing open *i* at `stepStart + i/rate`; each open runs in its own goroutine.

### `internal/payload`

```go
const FrameMin = 24 // magic(4) session(4) seq(8) scheduled_unix_ns(8)
func Encode(buf []byte, session uint32, seq uint64, scheduled time.Time) // buf len ≥ FrameMin; rest filled with Pattern(seq)
func Verify(buf []byte, session uint32, seq uint64) (scheduled time.Time, ok bool)
func Pattern(dst []byte, offset uint64)    // byte i = (offset+i) mod 251; used by source mock and bulk verification
```

Each session has a writer goroutine that sends frame *k* at its scheduled time and a reader goroutine that reads exactly one frame size per expected frame, verifies it and records `now − scheduled` (criteria 12, 13). Because the echo preserves order on a stream, no matching table is needed; a late writer under backpressure shows up as lag and latency, never as a skipped sample.

### `internal/hostinfo`

```go
func RaiseNofile() (soft, hard uint64, err error)
func EphemeralPorts() (lo, hi int, ok bool)                  // /proc/sys/net/ipv4/ip_local_port_range or sysctl on macOS
type CPUSampler struct{ /* allowed CPUs from sched affinity (/proc/self/status Cpus_allowed_list), last /proc/stat */ }
func NewCPUSampler(root string) *CPUSampler
func (s *CPUSampler) MaxBusyPct() float64                    // busiest allowed CPU since last call; macOS: process CPU / GOMAXPROCS
type ProcSample struct{ CPUPct float64; RSS uint64; FDs int; OK bool }
func SampleProc(root string, pid int, prev *ProcSample) ProcSample // /proc/<pid>/stat, status, fd
func ListenOverflows(root string) (uint64, bool)             // /proc/net/netstat TcpExt ListenOverflows
func TimeWait(root string) (int, bool)                       // /proc/net/sockstat "tw"
func CaptureEnv(o EnvOptions) (Env, error)                   // criterion 29; uname, /etc/os-release, /proc/cpuinfo, lscpu-free reads, sysctl list per OS
```

### `internal/results`

```go
func RunID(now time.Time, test, shortCommit string) string   // 20261012T141500Z-A2-3f2c1ab
type Params struct{ /* research #6 §8 params.json fields + thresholds + seed; never the password */ }
type SummaryRow struct{ /* research #6 §8 columns in order, PayloadMismatch after ClosedUnexpected */ }
type Writer struct{ /* dir, summary and timeseries files opened O_APPEND, header written when empty */ }
func Open(dir string) (*Writer, error)
func (w *Writer) Params(p Params) error
func (w *Writer) Summary(r SummaryRow) error
func (w *Writer) Second(r SeriesRow) error
func (w *Writer) Hist(point string, rep int, metric string, h *hdr.Histogram) error
func ReadReference(path string) (map[RefKey]SummaryRow, error) // rows with proxied=false, keyed by test, variant, workload, payload, sessions_target, rep
```

`timeseries.csv` columns: `run_id,point,rep,proxied,t_s,sessions_established,opens,failures,bytes_down,bytes_up,latency_us_p50,latency_us_p99,schedule_lag_us_p99,gen_core_max_pct,mock_core_max_pct,proxy_cpu_pct,proxy_rss_bytes,proxy_fds,listen_overflows,timewait_sockets`.

Histogram metrics per point: `tcp_connect`, `method`, `auth`, `request`, `handshake`, `latency` (heartbeat, probe or transaction), `schedule_lag`.

### `loadgen` command line

```
loadgen run   -mode hold|bulk-down|bulk-up|rr|churn  -proxy HOST:PORT | -direct
              -dest HOST:PORT[,HOST:PORT...]   (round-robin; names sent as ATYP 0x03)
              -src ADDR[,ADDR...]              (local bind addresses, round-robin)
              -test NAME -variant NAME -out DIR -reps N -rest 5s -seed N
              -reference FILE                  (summary.csv with proxied=false rows)
              -proxy-pid PID -mock-stats HOST:PORT[,...]
              hold:  -target N -step N -open-rate R -step-hold 30s -continue -expect-cap N
                     -payload 64 -interval 10s -duration 0 (0 = steps; >0 = one level for that long; lab uses -duration inf)
              bulk:  -sessions 1,2,5,... -warmup 10s -sustain 60s -open-rate R -probe HOST:PORT -verify
              rr:    -sessions ... -size S -rate-per-session X -open-rate R -sustain 60s
              churn: -rates 50,100,200,... -per-rate 10s
              thresholds: -handshake-p99 1s -echo-p99 100ms -lag-p99 10ms -core-max 80 -ref-ratio 1.5
loadgen probe -proxy HOST:PORT -dest HOST:PORT [-atyp 1|3|4] [-expect 0x00] [-timeout 15s]
loadgen env   -out FILE -proxy-pid PID -gen-pid PID -mock-pid PID -settings FILE -profile P -topology T [-override LIST]
```

0001/T6's smoke calls `loadgen run -mode hold -target 500 -step 500 -open-rate 100 -step-hold 30s -payload 64 -interval 1s -test smoke`. In the smoke, P7 is reported but not enforced (no reference run, 0001 design).

## Data and state

### A session in the generator

```
scheduled ──dial──▶ connected ──greeting──▶ method ──auth──▶ authed ──request──▶ established ──ramp-down FIN──▶ closed
     │                 │                      │               │                  │
     └─ fail_connect ◀─┴─ rejected_by_cap     └─ fail_method  └─ fail_auth       ├─ fail_reply_xx (before)
                                                                                 └─ closed_unexpected / payload_mismatch (after)
```

Bulk-up uses the mocks' `sink_bytes_in` counter for aggregate goodput so bytes from the echo probe are excluded, even when both listeners share a process. Its per-session distribution uses the bytes written by each generator connection.

Counters are per point, `atomic.Uint64`. Per-session byte counts (bulk) are an `[]atomic.Uint64` indexed by session number, snapshotted at the start and end of the sustain window for the per-session distribution and Jain's index.

### Load point evaluation

A point owns its counters, its `hdr.Recorder`s and a one-second ticker that rotates the recorders, samples `hostinfo` and the mock stats, and writes one `timeseries.csv` row. At the end of the window the point computes the summary row, applies P1–P6 (`pass`) and P7 plus the reference row (`valid`), writes `hist/`, and fills `notes` with the first failing criterion and a cause class:

| Evidence in the window | `notes` cause |
|---|---|
| `fail_connect` with timeouts while `proxy_fds` ≥ 95 % of the proxy's `RLIMIT_NOFILE` | `EMFILE` |
| `listen_overflows` increased | `listen-backlog` |
| `EADDRNOTAVAIL` on dial | `ephemeral-ports` |
| P5 or P6 failed while `proxy_cpu_pct` ≥ 95 % | `event-loop` |
| proxy RSS grew > 50 % within the window or the proxy died | `memory` |
| anything else | `unknown` |

### Stress runner

`run.sh` sources `lib.sh` and `params/<test>.env` (`TARGET`, `STEP`, `OPEN_RATE`, `GRID`, `SIZES`, `REPS`, `PROXY_CPUS=2-3`, `GEN_CPUS=4-7`, `MOCK_CPUS=8-9`, `GOMAXPROCS=4`, mock ports). Flow per test:

1. Preflight: `uname`, CPU count vs pinning plan, `git status --porcelain`, Go and Python present, `ulimit -n` raised to `2·N_max + 64` (criterion 33). Overrides: `ALLOW_UNPINNED`, `ALLOW_DIRTY`.
2. `make release`; `go build -o build/tools/ ./loadgen ./mocks` in `tools/`.
3. Start the mocks pinned with one listener per mode and per extra port; start `bin/socks5d` pinned with the stress user and an admin seeded as in 0001's smoke, stderr to `proxy.log` (log level `warn` set by `SET log-level warn`).
4. `socks5ctl SET` the varied settings (`max-clients` for A2 and B points above 1000, `allow-loopback on`), then `socks5ctl SETTINGS > settings.txt`; `loadgen env`.
5. Reference pass: `loadgen run -direct ...` writing `proxied=false` rows. Proxied pass: `loadgen run -proxy ... -reference summary.csv`.
6. A2 only: read the last passing level from `summary.csv`, rerun that level with `-step-hold 60s` (variant suffix `-confirm`).
7. B-rr only: read the median B-bulk goodput at each N from the latest B-bulk run (or `RR_CAPACITY` from the environment) and compute `-rate-per-session = frac · goodput / (N · S)`.
8. Stop: `SIGTERM` the proxy, wait 10 s, record status; kill mocks; write `README.md` (operator from `git config user.name`, purpose from `$RUN_PURPOSE`, overrides, exit statuses).

Credentials: `run.sh` generates a random stress password per run (`od -An -tx1 /dev/urandom`), exports it as `LOADGEN_PASS` and `S5MP_PASS`, and passes it to `socks5d` through the `-u` seed only (0003 criterion 62; 0004 overwrites it in argv memory). It is never written to the run directory.

Results directory: `docs/report/stress/<run-id>/` (criterion 28). The nightly workflow uploads them; a human curates and commits the runs the report cites (0001 criterion 34).

### `plot.py`

```python
def load_runs(dirs: list[Path]) -> tuple[list[dict], list[dict]]                       # (summary rows, env.json per run); csv module, no pandas
def aggregate(rows, key: tuple[str, ...], metric: str) -> list[Point]                   # Point(x, median, lo, hi), valid rows only
def chart_max_sessions(points_idle, points_active, env, out: Path) -> None
def chart_throughput(down, up, ref_down, ref_up, fairness, env, out: Path) -> None
def main(argv) -> int
```

`load_runs` and `aggregate` are pure and tested; only the two `chart_*` functions import matplotlib, so a gnuplot replacement swaps those two functions. Output: `docs/report/stress/max-sessions.{svg,png}`, `docs/report/stress/throughput.{svg,png}`, matplotlib's `svg.hashsalt` fixed and metadata dates removed so reruns over the same CSV produce identical SVG files (0007's freshness check).

### `mocks`

```
mocks -echo :9000[,:9010...] -sink :9001 -source :9002 -slow :9003 -reset :9004 -stats :9100
      -buf 16384 -slow-delay 2s -slow-rate 1024 -reset-after-bytes 0 -reset-after 0s -source-rate 0
```

One goroutine per accepted connection. Echo is a read-then-write-all loop over one buffer, so it never holds more than one buffer of unwritten data and stops reading while its peer is not reading (criterion 3). Counters are `atomic.Uint64`. Reset uses `(*net.TCPConn).SetLinger(0)` then `Close`. Stats: on accept of the stats listener, write the five lines and close; `core_max_pct` from `hostinfo.CPUSampler`.

### `mockdns`

```
mockdns -listen :53 -zone zone.txt
```

Zone lines: `<name> A <ipv4>`, `<name> AAAA <ipv6>`, `<name> servfail`, `<name> delay <duration>`; `#` comments. Names are case-insensitive, absolute or relative to nothing (no origin). Wire handling: parse the 12-byte header, require `QR=0`, `OPCODE=0`, `QDCOUNT=1`, read the question name label by label (no compression pointers expected in queries; a pointer is `FORMERR`), answer with the question copied and each answer's name as pointer `0xC00C`, TTL 5 s. Delays use a timer per query, so a delayed name never blocks other queries. The UDP listener drops new delayed packets when 256 timers are already pending to bound memory under overload. One UDP socket per listen address; no TCP (a `TC` answer is only produced if a zone exceeds 512 bytes, which the lab zone never does).

Lab zone (`tools/lab/zone.txt`), network `10.56.0.0/24` and `fd56::/64`:

| Name | Records | Purpose |
|---|---|---|
| `echo.lab.test` | A 10.56.0.10, AAAA fd56::10 | name `CONNECT` |
| `multi.lab.test` | A 10.56.0.250 (unassigned, dead), A 10.56.0.20 (mockdns host, no listener on mock ports: refused), A 10.56.0.10 (open) | FR-006 |
| `loopback.lab.test` | A 127.0.0.1 | FR-013 → `0x02` |
| `fail.lab.test` | servfail | → `0x04` |
| `slow.lab.test` | delay 6s, then A 10.56.0.10 | resolve timeout 5 s → `0x04` |

### Lab

`Dockerfile`, one image `socks5-lab` for every service:

```dockerfile
FROM ubuntu:24.04 AS base
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential pkg-config check libsubunit-dev gdb gdbserver valgrind heaptrack \
      linux-tools-generic golang-go python3 iproute2 procps curl ca-certificates \
    && rm -rf /var/lib/apt/lists/*
ARG FLAMEGRAPH_REF                         # pinned commit of brendangregg/FlameGraph
ADD https://github.com/brendangregg/FlameGraph/archive/${FLAMEGRAPH_REF}.tar.gz /opt/
FROM base AS lab
ARG PROFILE=release
COPY . /src
RUN make -C /src PROFILE=${PROFILE} all && \
    cd /src/tools && go build -o /usr/local/bin/ ./loadgen ./mocks ./mockdns
```

`.dockerignore` excludes `build/`, `bin/`, `.git/`, `docs/report/stress/`, so host objects (possibly macOS) never mix with container objects and the image does not depend on local results. `GIT_COMMIT` is passed as a build arg and set as a label.

`compose.yaml` (abridged):

```yaml
name: socks5-lab
x-lab: &lab
  image: socks5-lab:${PROFILE:-release}
  env_file: tools/lab/lab.env
  ulimits: { nofile: { soft: 131072, hard: 131072 } }
networks:
  lab:
    enable_ipv6: true
    ipam: { config: [ { subnet: 10.56.0.0/24 }, { subnet: "fd56::/64" } ] }
volumes: { accesslog: {} }
services:
  proxy:
    <<: *lab
    build: { context: ., target: lab, args: { PROFILE: "${PROFILE:-release}", FLAMEGRAPH_REF: "<pinned>" } }
    command: ["/src/tools/lab/proxy-entry.sh"]
    environment: { LAB_WRAP: "${LAB_WRAP:-none}" }
    networks: { lab: { ipv4_address: 10.56.0.2, ipv6_address: "fd56::2" } }
    dns: [10.56.0.20]
    ports: ["127.0.0.1:1080:1080", "127.0.0.1:2345:2345"]
    volumes: [accesslog:/var/log/socks5]
    healthcheck: { test: ["CMD", "loadgen", "probe", "-proxy", "127.0.0.1:1080", "-dest", "10.56.0.10:9000"], interval: 2s, retries: 30 }
    depends_on: [mocks, mockdns]
  mocks:    { <<: *lab, command: [mocks, -echo, ":9000", -sink, ":9001", -source, ":9002", -slow, ":9003", -reset, ":9004", -stats, ":9100"], networks: { lab: { ipv4_address: 10.56.0.10, ipv6_address: "fd56::10" } } }
  mockdns:  { <<: *lab, command: [mockdns, -listen, ":53", -zone, /src/tools/lab/zone.txt], networks: { lab: { ipv4_address: 10.56.0.20 } } }
  loadgen:  { <<: *lab, command: [sh, -c, 'loadgen run -mode hold -proxy 10.56.0.2:1080 -dest 10.56.0.10:9000 -target "$$LAB_SESSIONS" -step "$$LAB_SESSIONS" -open-rate "$$LAB_RATE" -interval "$$LAB_INTERVAL" -duration inf -out /tmp/lab'], networks: [lab], depends_on: { proxy: { condition: service_healthy } } }
  monitor:  { <<: *lab, network_mode: "service:proxy", command: [socks5ctl, -w, "2", METRICS], depends_on: { proxy: { condition: service_healthy } } }
  accesslog: { <<: *lab, command: [tail, -F, /var/log/socks5/access.log], volumes: [accesslog:/var/log/socks5:ro] }
  profile:
    <<: *lab
    profiles: [profile]
    pid: "service:proxy"
    network_mode: "service:proxy"
    cap_add: [SYS_ADMIN]
    volumes: ["./build/profile:/src/build/profile", accesslog:/var/log/socks5:ro]
    command: [sleep, infinity]
```

`proxy-entry.sh` (POSIX `sh`) starts `socks5d -u "$LAB_USER:$LAB_PASS" -u <admin seed>` on the default listeners (SOCKS on `0.0.0.0:1080` and `[::]:1080`, management on `127.0.0.1:8080` and `[::1]:8080`, 0003 criterion 53; the admin seed form is 0003 criterion 62 and 0004 criterion 37), under `gdbserver :2345` or `valgrind --error-exitcode=99 --leak-check=full` per `LAB_WRAP`. Its stdout goes to a FIFO read by `tee -a /var/log/socks5/access.log`, so ADR-0010's drain writes to a pipe and `tee` does the file writes. The script keeps the `socks5d` PID, traps `TERM` and `INT` to forward them to it, and waits on it, so `docker compose down` exercises FR-012 and the container's exit status is the proxy's.

`lab.env` holds lab-only credentials (`LAB_USER`, `LAB_PASS`, `S5MP_USER`, `S5MP_PASS`, `LOADGEN_USER`, `LOADGEN_PASS`) and `LAB_SESSIONS=100`, `LAB_RATE=10`, `LAB_INTERVAL=1s`. They protect nothing reachable from outside the host: SOCKS is published on host loopback only and management is never published. The file says so in its header.

Makefile additions (same style as 0001's targets):

```make
LAB_WRAP ?= none
LAB_WRAPS := none gdbserver valgrind
lab:
	@$(if $(filter $(LAB_WRAP),$(LAB_WRAPS)),,$(error LAB_WRAP must be one of: $(LAB_WRAPS)))
	@docker compose version >/dev/null 2>&1 || { echo "docker compose v2 not found" >&2; exit 1; }
	PROFILE=$(PROFILE) LAB_WRAP=$(LAB_WRAP) GIT_COMMIT=$$(git rev-parse --short HEAD 2>/dev/null || echo unknown) \
	  docker compose up --build --detach --wait
lab-down:
	docker compose down --volumes --remove-orphans
lab-tmux: lab
	sh tools/lab/tmux.sh
```

`tmux.sh` creates (or attaches to) session `socks5-lab` with a tiled window: `docker compose logs -f proxy`, `mocks`, `mockdns`, `loadgen`, `docker compose attach monitor` (read-only view), `accesslog`, and a shell pane with `docker compose exec proxy sh`. It exits 1 with an install hint when `tmux` is missing.

### Profiling scripts

`common.sh` provides `prof_run_id`, `prof_start_proxy <wrapper...>`, `prof_workload` (loadgen `bulk-down` N=50, 20 s sustain, plus `hold` 200 sessions at 1 s heartbeats; same mocks as the runner), `prof_stop_proxy` (`SIGTERM`, 30 s wait for valgrind), and `prof_need <tool> <hint>`.

| Script | Tool invocation | Report |
|---|---|---|
| `perf.sh [--attach PID]` | `perf record -F 999 -g --call-graph fp -o perf.data` (launch or `-p PID`) | `perf script \| stackcollapse-perf.pl \| flamegraph.pl > flame.svg`; `perf report --stdio > report.txt` always |
| `massif.sh` | `valgrind --tool=massif --massif-out-file=massif.out` | `ms_print massif.out > massif.txt` |
| `callgrind.sh` | `valgrind --tool=callgrind --callgrind-out-file=callgrind.out` | `callgrind_annotate callgrind.out > callgrind.txt` |
| `heaptrack.sh [--attach PID]` | `heaptrack -o heaptrack.out` (or `-p PID`) | `heaptrack_print heaptrack.out.* > heaptrack.txt` |

All require the `profile` build (`-O2 -g -fno-omit-frame-pointer -DNDEBUG`, ADR-0016) and refuse another profile unless `ALLOW_PROFILE=1`. Inside the lab they run as `docker compose --profile profile run profile tools/profile/perf.sh --attach $(pidof socks5d)`.

## Failure handling

| Failure | Handling |
|---|---|
| Dial or handshake error | classified (criterion 10), counted, the session goroutine exits and closes its conn once (`defer`) |
| Handshake exceeds the generator's own 15 s deadline | `FailOther`; the conn is closed |
| Write blocks under backpressure | the writer is late; lag and latency record it; no sample is dropped |
| Read error after establishment | `closed_unexpected` unless ramp-down started |
| Echo mismatch | `payload_mismatch`, session closed |
| `EMFILE` in the generator | counted as `fail_other` with `notes=gen-emfile` and the point marked invalid (the generator, not the proxy, ran out) |
| `RLIMIT_NOFILE` or port budget too small | exit 3 before opening anything (criterion 26) |
| Mock stats unreachable | `mock_core_max_pct` empty and the point invalid (`notes=mock-stats`), because P7 cannot be shown |
| `/proc` absent (macOS) | resource columns empty; P7 uses process CPU; run labelled `development` |
| Reference file missing or without the matching row | point invalid with `notes=no-reference` |
| Ctrl-C / `SIGTERM` to loadgen | context cancelled, FIN on every session, partial row written with `notes=interrupted`, exit 2 |
| Runner step fails | `trap 'cleanup' INT TERM EXIT` kills mocks and loadgen, `SIGTERM`s the proxy, writes `README.md`, keeps the directory |
| Proxy exits early or non-zero | runner records status and the last 50 lines of `proxy.log` in `README.md`, exits 1 |
| `TIME-WAIT` never drains in 120 s | continue, record the count in `notes` |
| mockdns malformed query | dropped or `FORMERR`; never panics (recover per packet is not needed because the parser bounds-checks every read) |
| `plot.py`: no valid rows, mixed platforms, matplotlib missing | exit 1 with the run name or the install hint |
| `make lab` with a bad `LAB_WRAP` or no compose v2 | fails before building |
| Proxy never healthy | `--wait` fails; `make lab` exits non-zero and prints `docker compose logs proxy` hint |
| Docker refuses `enable_ipv6` (old Engine without IPv6 support) | `make lab` fails with compose's network error; `tools/stress/README.md` names the Docker setting to enable. When the proxy container has no IPv6 address, `selftest.sh` skips the AAAA checks with a printed notice |
| Profiling tool missing or `perf_event_paranoid > 1` | exit 1 naming the piece and the lab command (criterion 50) |

## Decisions

- ADR-0012 (Go for load and mocks, Python for plots), ADR-0016 (lab services, profiles, `SYS_ADMIN` only on the profile service), ADR-0011 (Linux reference numbers, macOS development runs), ADR-0010 (the lab pipes stdout), ADR-0008 (auth on in every run), ADR-0019 (`allow-loopback on` only for loopback mocks, recorded).
- **Standard library only for Go, own histogram.** Keeps the tools free of third-party code while staff question 2 is open; HdrHistogram's layout and `.hgrm` format are reproduced so standard plotters read the files. T1 adds this as a consequence line in ADR-0012. Not a new ADR: it narrows how ADR-0012 is applied.
- **One generator process writes every result column**, including `/proc` samples of the proxy and the host counters, so runs on one host need no `pidstat`/`nstat` post-processing. `pidstat` remains the manual cross-check in `tools/stress/README.md`.
- **The proxy's compile flags are not copied into `env.json`.** The profile name plus the commit determine them (ADR-0016 table, ADR-0023); this replaces research #6's `cflags` field and avoids a Makefile target that prints flags.
- **A-active uses the NFR-025 echo threshold of 100 ms**, not research #6's 250 ms proposal, because NFR-025 is the binding text. Raising it needs an NFR-025 change.
- **The lab builds inside the image** instead of bind-mounting the tree, so macOS objects in `build/<profile>/` and Linux objects never share a directory; `make lab` rebuilds through Docker's layer cache.
- **The monitor and profile services share the proxy's network namespace** rather than moving the management listener off loopback, keeping ADR-0007's default even in the lab.
- **The lab's mock DNS is reached through Docker's embedded DNS** (`dns:` on the proxy service), which forwards names it does not own; `selftest.sh` checks resolution with `getent ahosts` inside the proxy first, so a Docker change shows up as a clear failure.
- **Go checks join `tooling.yml`** as a `go` job (`gofmt -l`, `go vet`, `go test -race ./...`, plus `python3 -m pytest tools/stress/plot_test.py` and `sh -n` over the new scripts). `tooling.yml` is the existing gate for repository tooling; 0001's `ci.yml` stays C-only.

## Test plan

**Go unit tests (`go test -race ./...`):**

- `hdr`: percentiles against exact sorted-array percentiles for 10⁶ seeded random values from three distributions (relative error ≤ 0.1 %); clamp above `highest`; `Merge` equals recording both; concurrent `Record` from 64 goroutines equals the serial count; `.hgrm` output parsed back gives the same percentiles.
- `socks5c` over `net.Pipe` with a scripted fake server: success with BND ATYP 1, 3, 4; reply delivered byte by byte; reply plus early echo bytes in one write (bytes stay readable); `0xFF`; auth status `0x01`; every reply code `0x01`–`0x08`; zero-byte close with and without `ExpectCap`; RST mid-reply; malformed version bytes; deadline expiry.
- `sched`: `At` arithmetic; `SleepUntil` lag ≥ 0 and cancellation.
- `payload`: encode/verify round trip, single-byte corruption detected, wrong seq detected, pattern continuity across offsets.
- `hostinfo`: fixture `/proc` trees (stat, status, fd, net/netstat, net/sockstat, sys/net) for parsing; `RaiseNofile` with injected limits.
- `results`: run-id format, header written once on append, column order equals research #6 §8 plus `payload_mismatch`, `ReadReference` keying.
- `loadgen` mode tests against in-process Go servers (a fake SOCKS5 proxy that relays to the in-process mocks): `hold` passes with 200 sessions; corrupting proxy → `payload_mismatch` and exit 1; proxy closing above a cap of 50 with `-expect-cap 50` → `rejected_by_cap` = extras and pass; same without `-expect-cap` → fail; artificially delayed reply → P5 fails; reference row missing → invalid; `bulk-down` Jain = 1 within 0.05 for equal sessions; `churn` finds the rate where the fake starts refusing.
- `mocks`: each mode over loopback, including reset producing `ECONNRESET` at the client and slow rate within 10 %; stats lines.
- `mockdns`: wire tests with hand-built packets: A, AAAA, ANY, NXDOMAIN, NODATA, servfail, delay (does not block a second query), `QDCOUNT=2`, QR=1, compression pointer in the question, truncated header, 512-byte truncation with `TC`; plus one round trip through `net.Resolver` with `PreferGo` and a custom `Dial` pointed at it.

**Python:** `plot_test.py` (pytest) for `load_runs` and `aggregate` on fixture CSVs: invalid rows excluded, median and min–max of three reps, mixed-platform detection; a render test that the four files are produced and the SVG is byte-identical across two runs.

**Runner (manual, recorded in the PR):** `run.sh A1` and `run.sh B-bulk-down` with `REPS=1` and a short grid on a Linux host, then `plot.py`; `run.sh` interrupted mid-point leaves a closed proxy and a `README.md`; `ALLOW_UNPINNED=1` labels the run.

**Lab (manual, recorded in the PR):** `make lab`, `tools/lab/selftest.sh` passes; `make lab PROFILE=asan`; `make lab LAB_WRAP=gdbserver` and attach from the host; `make lab-tmux`; `make lab-down` leaves `docker ps -a` and `docker volume ls` without lab objects; each profiling script once in the profile service, outputs listed in the PR.

**Stress scenarios that produce report numbers (T13):** A0, A1 (idle, active), A2 (idle, active, confirm), B-bulk-down, B-bulk-up, B-rr, three repetitions, on the reference Linux host, committed under `docs/report/stress/` with the two charts.
