# Profiling the proxy

These workloads exercise a profile build and produce traces for ADR-0016 and
spec 0006 criteria 49–50 (NFR-022). Use the stress runners for reference
measurements.

```sh
make lab PROFILE=profile
PROFILE=profile docker compose --profile profile run --rm profile sh tools/profile/perf.sh
PROFILE=profile docker compose --profile profile run --rm profile sh tools/profile/massif.sh
PROFILE=profile docker compose --profile profile run --rm profile sh tools/profile/callgrind.sh
PROFILE=profile docker compose --profile profile run --rm profile sh tools/profile/heaptrack.sh
```

Each command starts a separate proxy on loopback and runs a 50-session bulk
download for 20 seconds, followed by 200 echo sessions with one-second
heartbeats. It sends `SIGTERM` to the proxy it started. Run these commands
serially when their default ports are in use. Each prints its output directory
under `build/profile/`.

| Tool | Raw data | Report |
|---|---|---|
| perf | `perf.data` | `report.txt`, `flame.svg` |
| Massif | `massif.out` | `massif.txt` |
| Callgrind | `callgrind.out` | `callgrind.txt` |
| Heaptrack | `heaptrack*.gz` or `heaptrack*.zst` | `heaptrack.txt` |

perf and Heaptrack also accept `--attach PID`. For the running lab proxy, resolve
the PID inside the shared namespace:

```sh
PROFILE=profile docker compose --profile profile run --rm profile \
  sh -ec 'exec sh tools/profile/perf.sh --attach "$(pidof socks5d)"'
```

Attach mode leaves the selected process running and defaults to SOCKS port 1080.
`PROF_SOCKS_PORT` and `PROF_MGMT_PORT` select other ports. For a native Linux
run, build with `make profile`, build `loadgen` and `mocks` into `build/tools/`,
and install the relevant profiling tool and its report utilities. A kernel that
denies `perf_event_open` can block perf even when its executable is installed.
The profile service carries the extra capabilities for profiling, subject to
the Docker host's kernel policy.
