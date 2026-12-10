# 20261210T162419Z-B-rr-1be73cb

- Test: `B-rr`
- Purpose: time-boxed report run (tools/stress/timeboxed.sh)
- Operator: Uriel Sosa Vazquez
- Commit: `1be73cbce3218ae51e443a3c050d535eb97b9f9a`
- Topology: loopback, one host, unpinned (development, macOS)
- Overrides: development
- Proxy: exit 0 after SIGTERM
- Result: finished; see summary.csv
- Offered load derived from RR_CAPACITY=1000 MiB/s.

## loadgen passes

- `rr-16384-0.5-100-direct`: exit 2
- `rr-16384-0.5-100-proxied`: exit 1
- `rr-16384-0.5-1000-direct`: exit 0
- `rr-16384-0.5-1000-proxied`: exit 1
- `rr-16384-0.8-100-direct`: exit 0
- `rr-16384-0.8-100-proxied`: exit 1
- `rr-16384-0.8-1000-direct`: exit 0
- `rr-16384-0.8-1000-proxied`: exit 1
- `rr-16384-1.0-100-direct`: exit 0
- `rr-16384-1.0-100-proxied`: exit 1
- `rr-16384-1.0-1000-direct`: exit 0
- `rr-16384-1.0-1000-proxied`: exit 1

Exit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.
