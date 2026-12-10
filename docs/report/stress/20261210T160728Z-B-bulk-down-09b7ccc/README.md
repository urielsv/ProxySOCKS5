# 20261210T160728Z-B-bulk-down-09b7ccc

- Test: `B-bulk-down`
- Purpose: time-boxed report run (tools/stress/timeboxed.sh)
- Operator: Uriel Sosa Vazquez
- Commit: `09b7ccc7dac3cc3252523569ad4b2bb3d1b64329`
- Topology: loopback, one host, unpinned (development, macOS)
- Overrides: development
- Proxy: exit 0 after SIGTERM
- Result: finished; see summary.csv
- Grid extended to the A2 maximum of 4000 sessions from 20261210T154950Z-A2-2ef1a38.

## loadgen passes

- `bulk-down-1,10,100,1000,3000-direct`: exit 1
- `bulk-down-1,10,100,1000,3000-proxied`: exit 1

Exit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.
