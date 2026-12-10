# 20261210T154950Z-A2-2ef1a38

- Test: `A2`
- Purpose: time-boxed report run (tools/stress/timeboxed.sh)
- Operator: Uriel Sosa Vazquez
- Commit: `2ef1a3871612fd7065b41d81252df27716d912ae`
- Topology: loopback, one host, unpinned (development, macOS)
- Overrides: development
- Proxy: exit 0 after SIGTERM
- Result: finished; see summary.csv
- Last passing levels before confirmation: idle maximum 4000; active maximum 2000.

## loadgen passes

- `idle-direct`: exit 1
- `idle-proxied`: exit 1
- `idle-confirm-direct`: exit 0
- `idle-confirm-proxied`: exit 0
- `active-direct`: exit 1
- `active-proxied`: exit 1
- `active-confirm-direct`: exit 0
- `active-confirm-proxied`: exit 0

Exit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.
