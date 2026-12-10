# Recorded stress results

This directory holds the run directories and charts for the capacity and throughput measurements described in spec 0006. The [stress runner documentation](../../../tools/stress/README.md) gives the run order, host requirements and chart commands.

- `results.md`: the summary included in report section 7.4, in Spanish (ADR-0024). It records the measured maximum, its cause and the ratios to the direct references.
- `max-sessions.{svg,png}`, `throughput.{svg,png}`: the charts from `tools/stress/plot.py --include-invalid`.
- `<run-id>/`: one directory per run of `tools/stress/timeboxed.sh` on 2026-12-10. They are development runs (macOS, unpinned, default sysctls), not reference-platform runs (ADR-0011). Their `hist/` latency histograms (about 40 MB) stay local: `summary.csv` already holds the percentiles the report uses, so add `/docs/report/stress/*/hist/` to `.git/info/exclude`.
