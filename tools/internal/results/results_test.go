package results

import (
	"encoding/csv"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hdr"
)

func TestRunID(t *testing.T) {
	now := time.Date(2026, 10, 12, 14, 15, 0, 0, time.UTC)
	if got := RunID(now, "A2", "3f2c1ab"); got != "20261012T141500Z-A2-3f2c1ab" {
		t.Fatalf("id %s", got)
	}
}

func TestSummaryHeaderPlacesMismatchAfterClosed(t *testing.T) {
	h := SummaryHeader()
	joined := strings.Join(h, ",")
	if !strings.Contains(joined, "closed_unexpected,payload_mismatch,") {
		t.Fatalf("header %s", joined)
	}
	if h[0] != "run_id" || h[len(h)-1] != "notes" {
		t.Fatalf("ends %s ... %s", h[0], h[len(h)-1])
	}
}

func TestHeaderOnceThenAppend(t *testing.T) {
	dir := t.TempDir()
	w, err := Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	row := SummaryRow{RunID: "r", Point: "2", Rep: 1, Test: "t", Workload: "hold", Pass: true, Valid: true, Notes: "ok, fine"}
	if err := w.Summary(row); err != nil {
		t.Fatal(err)
	}
	if err := w.Second(SeriesRow{RunID: "r", Point: "2", Rep: 1, TSec: 1, GenCoreOK: true, GenCore: 1.5}); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	w, err = Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	row.Point = "4"
	if err := w.Summary(row); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	recs := readCSV(t, filepath.Join(dir, "summary.csv"))
	if len(recs) != 3 {
		t.Fatalf("rows %d, want header + 2", len(recs))
	}
	if strings.Join(recs[0], ",") != strings.Join(SummaryHeader(), ",") {
		t.Fatalf("header %v", recs[0])
	}
	if recs[2][1] != "4" {
		t.Fatalf("second point %q", recs[2][1])
	}
	series := readCSV(t, filepath.Join(dir, "timeseries.csv"))
	if strings.Join(series[0], ",") != strings.Join(SeriesHeader(), ",") {
		t.Fatalf("series header %v", series[0])
	}
	// proxy columns are blank when the sampler did not run
	if series[1][15] != "" || series[1][13] != "1.50" {
		t.Fatalf("series %v", series[1])
	}
}

func TestReadReferenceKeepsDirectRows(t *testing.T) {
	dir := t.TempDir()
	w, err := Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	direct := SummaryRow{RunID: "r", Point: "2", Rep: 1, Test: "A1", Variant: "idle", Workload: "hold", Payload: 64, SessionsTarget: 2, Pass: true, Valid: true}
	proxied := direct
	proxied.Proxied = true
	proxied.Pass = false
	if err := w.Summary(direct); err != nil || w.Summary(proxied) != nil {
		t.Fatal(err)
	}
	h := hdr.New(1, int64(time.Hour), 3)
	h.Record(1000)
	if err := w.Hist("2", 1, "handshake", h); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(filepath.Join(dir, "hist", "2-1-handshake.hgrm")); err != nil {
		t.Fatal(err)
	}
	got, err := ReadReference(filepath.Join(dir, "summary.csv"))
	if err != nil {
		t.Fatal(err)
	}
	if len(got) != 1 {
		t.Fatalf("rows %d", len(got))
	}
	key := RefKey{Test: "A1", Variant: "idle", Workload: "hold", Payload: 64, SessionsTarget: 2, Rep: 1}
	row, ok := got[key]
	if !ok || !row.Pass {
		t.Fatalf("missing pass row %+v", got)
	}
}

func TestParamsOmitPassword(t *testing.T) {
	dir := t.TempDir()
	w, err := Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	if err := w.Params(Params{Test: "t", Mode: "hold", Dest: []string{"127.0.0.1:9"}, Target: 2, Payload: 64}); err != nil {
		t.Fatal(err)
	}
	b, err := os.ReadFile(filepath.Join(dir, "params.json"))
	if err != nil {
		t.Fatal(err)
	}
	if strings.Contains(string(b), "pass") {
		t.Fatalf("params mention a password field:\n%s", b)
	}
	_ = w.Close()
}

func readCSV(t *testing.T, path string) [][]string {
	t.Helper()
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	recs, err := csv.NewReader(f).ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	return recs
}

// Spec 0006 criterion 23 (NFR-025).
func TestBulkReferenceMustBeValidAndMeetRatio(t *testing.T) {
	for _, tc := range []struct {
		name    string
		goodput uint64
		valid   bool
		want    string
	}{
		{"exact threshold", 150, true, ""},
		{"below threshold", 149, true, "reference-ratio"},
		{"failed P7", 200, false, "reference-invalid"},
	} {
		t.Run(tc.name, func(t *testing.T) {
			row := SummaryRow{Proxied: true, Workload: "bulk-down", Goodput: 100}
			ref := SummaryRow{Pass: true, Valid: tc.valid, Goodput: tc.goodput}
			if got := row.CheckReference(ref, true, 1.5); got != tc.want {
				t.Fatalf("CheckReference = %q, want %q", got, tc.want)
			}
		})
	}
}

// Spec 0006 results compatibility (NFR-005).
// Existing hold runs can still be extended using their original CSV schema.
func TestAppendHoldResultsToLegacyHeader(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "summary.csv")
	header := SummaryHeader()
	bulkStart := slices.Index(header, "goodput_bps")
	legacy := append(append([]string(nil), header[:bulkStart]...), "pass", "valid", "notes")
	if err := os.WriteFile(path, []byte(strings.Join(legacy, ",")+"\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	w, err := Open(dir)
	if err != nil {
		t.Fatal(err)
	}
	if err := w.Summary(SummaryRow{Workload: "hold", Pass: true, Notes: "example"}); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	records, err := csv.NewReader(f).ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	if len(records) != 2 || records[1][len(legacy)-1] != "example" {
		t.Fatalf("legacy records: %v", records)
	}
}
