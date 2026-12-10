# 20261210T153416Z-A0-61fdba3

- Test: `A0`
- Purpose: time-boxed report run (tools/stress/timeboxed.sh)
- Operator: Uriel Sosa Vazquez
- Commit: `61fdba34ded32b58708aede1127a4e778cea2232`
- Topology: loopback, one host, unpinned (development, macOS)
- Overrides: development
- Proxy: exit 0 after SIGTERM
- Result: finished; see summary.csv
- Sustainable open rate: 1000 sessions/s; A1 and A2 ramp at half of it.

## loadgen passes

- `churn-direct`: exit 2
- `churn-proxied`: exit 2

Exit codes: 0 pass, 1 a point failed, 2 a point was invalid or the pass was interrupted, 3 setup error.
