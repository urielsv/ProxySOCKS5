// Package results writes one stress run: params, summary, the per-second
// series and histogram files. The password is not a field of any of them.
package results

import (
	"encoding/csv"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"sync"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hdr"
)

// RunID is YYYYMMDDTHHMMSSZ-<test>-<short-commit>, in UTC.
func RunID(now time.Time, test, shortCommit string) string {
	return now.UTC().Format("20060102T150405Z") + "-" + test + "-" + shortCommit
}

// Params is the reproducible input of a run. It has no password field.
type Params struct {
	Levels          []int    `json:"levels,omitempty"`
	RRRate          float64  `json:"rate_per_session,omitempty"`
	Warmup          float64  `json:"warmup_s,omitempty"`
	Sustain         float64  `json:"sustain_s,omitempty"`
	PerRate         float64  `json:"per_rate_s,omitempty"`
	Probe           string   `json:"probe,omitempty"`
	Verify          bool     `json:"verify,omitempty"`
	Test            string   `json:"test"`
	Variant         string   `json:"variant"`
	Mode            string   `json:"mode"`
	Direct          bool     `json:"direct"`
	Proxy           string   `json:"proxy,omitempty"`
	Dest            []string `json:"dest"`
	Src             []string `json:"src,omitempty"`
	Target          int      `json:"target"`
	Step            int      `json:"step"`
	OpenRate        float64  `json:"open_rate"`
	StepHoldSeconds float64  `json:"step_hold_s"`
	Continue        bool     `json:"continue"`
	ExpectCap       *int     `json:"expect_cap"`
	Payload         int      `json:"payload"`
	IntervalSeconds float64  `json:"interval_s"`
	DurationSeconds float64  `json:"duration_s"`
	Reps            int      `json:"reps"`
	Seed            int64    `json:"seed"`
	HandshakeP99ms  int64    `json:"handshake_p99_ms"`
	EchoP99ms       int64    `json:"echo_p99_ms"`
	LagP99ms        int64    `json:"lag_p99_ms"`
	CoreMax         float64  `json:"core_max"`
	RefRatio        float64  `json:"ref_ratio"`
}

// SummaryRow is one load point. PayloadMismatch sits immediately after
// ClosedUnexpected; the columns before that are the counts the report reads.
type SummaryRow struct {
	RunID, Point, Test, Variant, Workload, Notes               string
	Rep                                                        int
	Proxied, Pass, Valid                                       bool
	Payload, SessionsTarget                                    int
	Scheduled, Established, Rejected                           uint64
	FailConnect, FailMethod, FailAuth, FailOther               uint64
	FailReply                                                  [8]uint64
	ClosedUnexpected, PayloadMismatch                          uint64
	HandshakeP50, HandshakeP99, HandshakeMax                   uint64
	EchoP50, EchoP99, EchoMax                                  uint64
	LagP99                                                     uint64
	Goodput, ReferenceGoodput                                  uint64
	ReferenceRatio                                             float64
	PerSessionMin, PerSessionP10, PerSessionP50, PerSessionP90 uint64
	JainIndex                                                  float64
	OpenRate                                                   int
}

func (r SummaryRow) bulk() bool {
	return r.Workload == "bulk-down" || r.Workload == "bulk-up"
}

// SummaryHeader is the summary.csv column order.
func SummaryHeader() []string {
	h := []string{
		"run_id", "point", "rep", "proxied", "test", "variant", "workload",
		"payload", "sessions_target", "sessions_scheduled", "sessions_established",
		"rejected_by_cap", "fail_connect", "fail_method", "fail_auth",
	}
	for code := 1; code <= 8; code++ {
		h = append(h, fmt.Sprintf("fail_reply_%02x", code))
	}
	h = append(h,
		"fail_other", "closed_unexpected", "payload_mismatch",
		"handshake_us_p50", "handshake_us_p99", "handshake_us_max",
		"echo_us_p50", "echo_us_p99", "echo_us_max", "schedule_lag_us_p99",
		"goodput_bps", "reference_goodput_bps", "reference_ratio",
		"per_session_bps_min", "per_session_bps_p10", "per_session_bps_p50", "per_session_bps_p90",
		"jain_index", "open_rate", "pass", "valid", "notes",
	)
	return h
}

func (r SummaryRow) record() []string {
	out := []string{
		r.RunID, r.Point, strconv.Itoa(r.Rep), strconv.FormatBool(r.Proxied),
		r.Test, r.Variant, r.Workload, strconv.Itoa(r.Payload), strconv.Itoa(r.SessionsTarget),
		u(r.Scheduled), u(r.Established), u(r.Rejected),
		u(r.FailConnect), u(r.FailMethod), u(r.FailAuth),
	}
	for _, n := range r.FailReply {
		out = append(out, u(n))
	}
	goodput, refGoodput, ratio := "", "", ""
	minRate, p10, p50, p90, jain, openRate := "", "", "", "", "", ""
	if r.bulk() {
		goodput = u(r.Goodput)
		minRate, p10, p50, p90 = u(r.PerSessionMin), u(r.PerSessionP10), u(r.PerSessionP50), u(r.PerSessionP90)
		jain = strconv.FormatFloat(r.JainIndex, 'f', -1, 64)
		if r.ReferenceGoodput > 0 {
			refGoodput = u(r.ReferenceGoodput)
			ratio = strconv.FormatFloat(r.ReferenceRatio, 'f', -1, 64)
		}
	}
	if r.Workload == "churn" {
		openRate = strconv.Itoa(r.OpenRate)
	}
	out = append(out,
		u(r.FailOther), u(r.ClosedUnexpected), u(r.PayloadMismatch),
		u(r.HandshakeP50), u(r.HandshakeP99), u(r.HandshakeMax),
		u(r.EchoP50), u(r.EchoP99), u(r.EchoMax), u(r.LagP99),
		goodput, refGoodput, ratio, minRate, p10, p50, p90, jain, openRate, strconv.FormatBool(r.Pass), strconv.FormatBool(r.Valid), r.Notes,
	)
	return out
}

func u(n uint64) string { return strconv.FormatUint(n, 10) }

// Older summaries end in pass/valid/notes but have fewer workload columns.
func withoutColumns(record []string, n int) []string {
	first := len(record) - 3 - n
	return append(record[:first:first], record[len(record)-3:]...)
}

// CheckReference applies the direct-pass and bulk headroom checks to one point.
func (r *SummaryRow) CheckReference(direct SummaryRow, found bool, minRatio float64) string {
	if !found {
		return "no-reference"
	}
	if direct.Proxied || !direct.Pass || !direct.Valid {
		return "reference-invalid"
	}
	if !r.bulk() {
		return ""
	}
	r.ReferenceGoodput = direct.Goodput
	if r.Goodput == 0 || direct.Goodput == 0 {
		return "reference-ratio"
	}
	r.ReferenceRatio = float64(direct.Goodput) / float64(r.Goodput)
	if r.ReferenceRatio < minRatio {
		return "reference-ratio"
	}
	return ""
}

// SeriesRow is one second. Absent measurements stay blank, not zero.
type SeriesRow struct {
	RunID, Point                       string
	Rep                                int
	Proxied                            bool
	TSec                               int
	Established, Opens, Failures       uint64
	BytesDown, BytesUp                 uint64
	LatencyP50, LatencyP99, LagP99     uint64
	GenCore                            float64
	GenCoreOK                          bool
	MockCoreOK, ProxyCPUOK, ProxyRSSOK bool
	ProxyFDsOK, ListenOK, TimeWaitOK   bool
	MockCore, ProxyCPU                 float64
	ProxyRSS, ListenOverflows          uint64
	ProxyFDs, TimeWait                 int
}

// SeriesHeader is the timeseries.csv column order from the design.
func SeriesHeader() []string {
	return []string{
		"run_id", "point", "rep", "proxied", "t_s", "sessions_established",
		"opens", "failures", "bytes_down", "bytes_up",
		"latency_us_p50", "latency_us_p99", "schedule_lag_us_p99",
		"gen_core_max_pct", "mock_core_max_pct", "proxy_cpu_pct", "proxy_rss_bytes",
		"proxy_fds", "listen_overflows", "timewait_sockets",
	}
}

func (r SeriesRow) record() []string {
	optF := func(ok bool, v float64) string {
		if !ok {
			return ""
		}
		return strconv.FormatFloat(v, 'f', 2, 64)
	}
	optU := func(ok bool, v uint64) string {
		if !ok {
			return ""
		}
		return u(v)
	}
	optI := func(ok bool, v int) string {
		if !ok {
			return ""
		}
		return strconv.Itoa(v)
	}
	return []string{
		r.RunID, r.Point, strconv.Itoa(r.Rep), strconv.FormatBool(r.Proxied), strconv.Itoa(r.TSec),
		u(r.Established), u(r.Opens), u(r.Failures), u(r.BytesDown), u(r.BytesUp),
		u(r.LatencyP50), u(r.LatencyP99), u(r.LagP99),
		optF(r.GenCoreOK, r.GenCore), optF(r.MockCoreOK, r.MockCore), optF(r.ProxyCPUOK, r.ProxyCPU),
		optU(r.ProxyRSSOK, r.ProxyRSS), optI(r.ProxyFDsOK, r.ProxyFDs),
		optU(r.ListenOK, r.ListenOverflows), optI(r.TimeWaitOK, r.TimeWait),
	}
}

// RefKey identifies the reference row of one point.
type RefKey struct {
	Test, Variant, Workload string
	Payload, SessionsTarget int
	Rep                     int
}

// Writer appends summary and timeseries rows. The header is written only when
// the file is empty, so a second open of the same directory continues it.
type Writer struct {
	dir            string
	mu             sync.Mutex
	sum            *os.File
	ser            *os.File
	sumW           *csv.Writer
	summaryColumns int
	serW           *csv.Writer
}

// Open creates the run directory and the hist directory.
func Open(dir string) (*Writer, error) {
	if err := os.MkdirAll(filepath.Join(dir, "hist"), 0o755); err != nil {
		return nil, err
	}
	w := &Writer{dir: dir}
	var err error
	header := SummaryHeader()
	if w.sum, w.sumW, w.summaryColumns, err = openCSV(filepath.Join(dir, "summary.csv"), header, withoutColumns(header, 6), withoutColumns(header, 9)); err != nil {
		return nil, err
	}
	if w.ser, w.serW, _, err = openCSV(filepath.Join(dir, "timeseries.csv"), SeriesHeader()); err != nil {
		_ = w.sum.Close()
		return nil, err
	}
	return w, nil
}

func openCSV(path string, header []string, legacyHeaders ...[]string) (*os.File, *csv.Writer, int, error) {
	f, err := os.OpenFile(path, os.O_RDWR|os.O_CREATE|os.O_APPEND, 0o644)
	if err != nil {
		return nil, nil, 0, err
	}
	st, err := f.Stat()
	if err != nil {
		_ = f.Close()
		return nil, nil, 0, err
	}
	columns := len(header)
	cw := csv.NewWriter(f)
	if st.Size() == 0 {
		if err := cw.Write(header); err != nil {
			_ = f.Close()
			return nil, nil, 0, err
		}
		cw.Flush()
		if err := cw.Error(); err != nil {
			_ = f.Close()
			return nil, nil, 0, err
		}
	}
	if st.Size() != 0 {
		existing, err := csv.NewReader(f).Read()
		if err != nil {
			_ = f.Close()
			return nil, nil, 0, err
		}
		switch {
		case slices.Equal(existing, header):
		case slices.ContainsFunc(legacyHeaders, func(legacy []string) bool { return slices.Equal(existing, legacy) }):
			columns = len(existing)
		default:
			_ = f.Close()
			return nil, nil, 0, fmt.Errorf("results: unexpected CSV header in %s", path)
		}
	}
	return f, cw, columns, nil
}

// Close flushes and closes the CSV files.
func (w *Writer) Close() error {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.sumW.Flush()
	w.serW.Flush()
	err1 := w.sumW.Error()
	err2 := w.serW.Error()
	err3 := w.sum.Close()
	err4 := w.ser.Close()
	if err1 != nil {
		return err1
	}
	if err2 != nil {
		return err2
	}
	if err3 != nil {
		return err3
	}
	return err4
}

// Params writes params.json. p must not carry a password; the type has no field for one.
func (w *Writer) Params(p Params) error {
	b, err := json.MarshalIndent(p, "", "  ")
	if err != nil {
		return err
	}
	b = append(b, '\n')
	return os.WriteFile(filepath.Join(w.dir, "params.json"), b, 0o644)
}

// StubREADME writes a one-line README when the runner has not written one yet.
func (w *Writer) StubREADME(id string) error {
	path := filepath.Join(w.dir, "README.md")
	f, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o644)
	if err != nil {
		if os.IsExist(err) {
			return nil
		}
		return err
	}
	_, err = io.WriteString(f, "run "+id+"\n")
	cerr := f.Close()
	if err != nil {
		return err
	}
	return cerr
}

// Summary appends one point.
func (w *Writer) Summary(r SummaryRow) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	record := r.record()
	if w.summaryColumns < len(record) {
		if r.Workload != "" && r.Workload != "hold" {
			return fmt.Errorf("results: traffic workloads require a new run directory")
		}
		record = withoutColumns(record, len(record)-w.summaryColumns)
	}
	if err := w.sumW.Write(record); err != nil {
		return err
	}
	w.sumW.Flush()
	return w.sumW.Error()
}

// Second appends one timeseries sample.
func (w *Writer) Second(r SeriesRow) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if err := w.serW.Write(r.record()); err != nil {
		return err
	}
	w.serW.Flush()
	return w.serW.Error()
}

// Hist writes hist/<point>-<rep>-<metric>.hgrm.
func (w *Writer) Hist(point string, rep int, metric string, h *hdr.Histogram) error {
	path := filepath.Join(w.dir, "hist", fmt.Sprintf("%s-%d-%s.hgrm", point, rep, metric))
	f, err := os.Create(path)
	if err != nil {
		return err
	}
	werr := h.WriteHgrm(f, 1)
	cerr := f.Close()
	if werr != nil {
		return werr
	}
	return cerr
}

// ReadReference returns proxied=false rows keyed by the point identity.
func ReadReference(path string) (map[RefKey]SummaryRow, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	r := csv.NewReader(f)
	r.FieldsPerRecord = -1
	rows, err := r.ReadAll()
	if err != nil {
		return nil, err
	}
	if len(rows) == 0 {
		return map[RefKey]SummaryRow{}, nil
	}
	col := map[string]int{}
	for i, name := range rows[0] {
		col[name] = i
	}
	out := map[RefKey]SummaryRow{}
	for _, rec := range rows[1:] {
		if field(rec, col, "proxied") != "false" {
			continue
		}
		payload, err := strconv.Atoi(field(rec, col, "payload"))
		if err != nil {
			return nil, fmt.Errorf("results: payload: %w", err)
		}
		sessions, err := strconv.Atoi(field(rec, col, "sessions_target"))
		if err != nil {
			return nil, fmt.Errorf("results: sessions_target: %w", err)
		}
		rep, err := strconv.Atoi(field(rec, col, "rep"))
		if err != nil {
			return nil, fmt.Errorf("results: rep: %w", err)
		}
		mismatch, err := parseU(field(rec, col, "payload_mismatch"))
		if err != nil {
			return nil, fmt.Errorf("results: payload_mismatch: %w", err)
		}
		goodput, err := parseU(field(rec, col, "goodput_bps"))
		if err != nil {
			return nil, fmt.Errorf("results: goodput_bps: %w", err)
		}
		row := SummaryRow{
			Goodput:         goodput,
			Test:            field(rec, col, "test"),
			Variant:         field(rec, col, "variant"),
			Workload:        field(rec, col, "workload"),
			Payload:         payload,
			SessionsTarget:  sessions,
			Rep:             rep,
			Pass:            field(rec, col, "pass") == "true",
			Valid:           field(rec, col, "valid") == "true",
			PayloadMismatch: mismatch,
		}
		out[RefKey{row.Test, row.Variant, row.Workload, row.Payload, row.SessionsTarget, row.Rep}] = row
	}
	return out, nil
}

func field(rec []string, col map[string]int, name string) string {
	i, ok := col[name]
	if !ok || i >= len(rec) {
		return ""
	}
	return rec[i]
}

func parseU(s string) (uint64, error) {
	if s == "" {
		return 0, nil
	}
	return strconv.ParseUint(s, 10, 64)
}
