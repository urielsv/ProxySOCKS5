# 20261210T154251Z-A1-c368a98

- Test: `A1`
- Purpose: time-boxed report run (tools/stress/timeboxed.sh)
- Operator: Uriel Sosa Vazquez
- Commit: `2ef1a3871612fd7065b41d81252df27716d912ae`
- Topology: loopback, one host, unpinned (development, macOS)
- Overrides: development
- Proxy: exit 0 after SIGTERM
- Result: finished; see summary.csv

## loadgen passes

- `idle-direct`: exit 0
- `idle-proxied`: exit 0
- `active-direct`: exit 0
- `active-proxied`: exit 0

Exit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.
