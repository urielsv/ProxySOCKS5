package hdr

import (
	"bytes"
	"math"
	"math/rand"
	"sort"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"
)

func TestPercentilesWithinPointOnePercent(t *testing.T) {
	const n = 1_000_000
	h := newTestHist()
	dists := []struct {
		name string
		gen  func(r *rand.Rand) int64
	}{
		{"uniform", func(r *rand.Rand) int64 { return 1_000 + r.Int63n(1_000_000_000) }},
		{"loguniform", func(r *rand.Rand) int64 {
			u := r.Float64()
			return int64(math.Exp(math.Log(1e3) + u*math.Log(1e9/1e3)))
		}},
		{"bimodal", func(r *rand.Rand) int64 {
			if r.Intn(2) == 0 {
				return 5_000_000 + r.Int63n(500_000)
			}
			return 80_000_000 + r.Int63n(2_000_000)
		}},
	}
	ps := []float64{50, 90, 99, 99.9, 100}
	for _, d := range dists {
		t.Run(d.name, func(t *testing.T) {
			h.Reset()
			rng := rand.New(rand.NewSource(1))
			vals := make([]int64, n)
			for i := 0; i < n; i++ {
				vals[i] = d.gen(rng)
				h.Record(vals[i])
			}
			sort.Slice(vals, func(i, j int) bool { return vals[i] < vals[j] })
			if h.Count() != n {
				t.Fatalf("count = %d", h.Count())
			}
			for _, p := range ps {
				got := h.ValueAtPercentile(p)
				exact := exactPercentile(vals, p)
				rel := math.Abs(float64(got-exact)) / float64(exact)
				if rel > 0.001 {
					t.Fatalf("p%g got %d exact %d rel %.4f%%", p, got, exact, rel*100)
				}
			}
		})
	}
}

func TestClampUpdatesMaxAndTopBucket(t *testing.T) {
	highest := int64(time.Hour)
	clamped := newTestHist()
	top := newTestHist()
	raw := highest + 1_000_000_000
	clamped.Record(raw)
	top.Record(highest)
	if clamped.Count() != 1 {
		t.Fatalf("count = %d", clamped.Count())
	}
	if clamped.Max() != raw {
		t.Fatalf("max = %d, want %d", clamped.Max(), raw)
	}
	if clamped.ValueAtPercentile(100) != top.ValueAtPercentile(100) {
		t.Fatalf("clamped percentile %d, top bucket %d", clamped.ValueAtPercentile(100), top.ValueAtPercentile(100))
	}
}

func TestOneMicrosecondHasThreeSignificantDigits(t *testing.T) {
	r := NewRecorder()
	for _, v := range []int64{1_000, 1_500, 10_000, 1_000_000, int64(time.Second), int64(time.Hour)} {
		r.Record(v)
		got := r.Rotate().ValueAtPercentile(100)
		rel := math.Abs(float64(got-v)) / float64(v)
		if rel > 0.001 {
			t.Fatalf("value %d reported %d (%.3f%%)", v, got, rel*100)
		}
	}
}

func TestMergeEqualsRecordingBoth(t *testing.T) {
	a := newTestHist()
	b := newTestHist()
	both := newTestHist()
	rng := rand.New(rand.NewSource(7))
	for i := 0; i < 10000; i++ {
		v := 2_000_000 + rng.Int63n(50_000_000)
		if i%2 == 0 {
			a.Record(v)
		} else {
			b.Record(v)
		}
		both.Record(v)
	}
	a.Merge(b)
	if a.Count() != both.Count() || a.Max() != both.Max() {
		t.Fatalf("merged count/max %d/%d, both %d/%d", a.Count(), a.Max(), both.Count(), both.Max())
	}
	for _, p := range []float64{50, 99, 100} {
		if a.ValueAtPercentile(p) != both.ValueAtPercentile(p) {
			t.Fatalf("p%g merged %d both %d", p, a.ValueAtPercentile(p), both.ValueAtPercentile(p))
		}
	}
}

func TestConcurrentRecordCount(t *testing.T) {
	h := newTestHist()
	const goroutines = 64
	const each = 1000
	var wg sync.WaitGroup
	wg.Add(goroutines)
	for g := 0; g < goroutines; g++ {
		go func() {
			defer wg.Done()
			for i := 0; i < each; i++ {
				h.Record(5_000_000)
			}
		}()
	}
	wg.Wait()
	if h.Count() != goroutines*each {
		t.Fatalf("count = %d, want %d", h.Count(), goroutines*each)
	}
}

func TestHgrmRoundTrip(t *testing.T) {
	h := newTestHist()
	rng := rand.New(rand.NewSource(3))
	for i := 0; i < 10000; i++ {
		h.Record(2_000_000 + rng.Int63n(20_000_000))
	}
	var buf bytes.Buffer
	if err := h.WriteHgrm(&buf, 1); err != nil {
		t.Fatal(err)
	}
	parsed := parseHgrm(t, buf.String())
	for _, p := range []float64{50, 90, 99, 99.9, 100} {
		got := h.ValueAtPercentile(p)
		fromFile := valueFromHgrm(parsed, p, h.Count())
		if got != fromFile {
			t.Fatalf("p%g histogram %d file %d", p, got, fromFile)
		}
	}
}

func TestRecorderRotateAndReset(t *testing.T) {
	r := NewRecorder()
	for i := 0; i < 10; i++ {
		r.Record(2_000_000)
	}
	old := r.Rotate()
	if old.Count() != 10 {
		t.Fatalf("interval count = %d", old.Count())
	}
	if r.Window().Count() != 10 {
		t.Fatalf("window = %d", r.Window().Count())
	}
	for i := 0; i < 5; i++ {
		r.Record(3_000_000)
	}
	if r.Window().Count() != 10 {
		t.Fatalf("window grew during the new interval: %d", r.Window().Count())
	}
	r.Rotate()
	if r.Window().Count() != 15 {
		t.Fatalf("window = %d, want 15", r.Window().Count())
	}
	r.ResetWindow()
	if r.Window().Count() != 0 {
		t.Fatalf("window after reset = %d", r.Window().Count())
	}
}

func TestRecorderConcurrentRotateKeepsCount(t *testing.T) {
	r := NewRecorder()
	const goroutines = 64
	const each = 200
	var wg sync.WaitGroup
	wg.Add(goroutines + 1)
	for g := 0; g < goroutines; g++ {
		go func() {
			defer wg.Done()
			for i := 0; i < each; i++ {
				r.Record(4_000_000)
			}
		}()
	}
	go func() {
		defer wg.Done()
		for i := 0; i < 20; i++ {
			r.Rotate()
		}
	}()
	wg.Wait()
	r.Rotate()
	if got := r.Window().Count(); got != goroutines*each {
		t.Fatalf("window = %d, want %d", got, goroutines*each)
	}
}

func newTestHist() *Histogram { return New(1, int64(time.Hour), 3) }

func exactPercentile(sorted []int64, p float64) int64 {
	n := len(sorted)
	threshold := int(math.Ceil(p / 100 * float64(n)))
	if threshold < 1 {
		threshold = 1
	}
	if threshold > n {
		threshold = n
	}
	return sorted[threshold-1]
}

type hgrmRow struct {
	value int64
	cum   uint64
}

func parseHgrm(t *testing.T, text string) []hgrmRow {
	t.Helper()
	sawHeader := false
	var rows []hgrmRow
	for _, line := range strings.Split(text, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		if strings.Contains(line, "Value") {
			sawHeader = true
			continue
		}
		f := strings.Fields(line)
		if len(f) < 3 {
			t.Fatalf("row %q", line)
		}
		v, err := strconv.ParseFloat(f[0], 64)
		if err != nil {
			t.Fatal(err)
		}
		cum, err := strconv.ParseUint(f[2], 10, 64)
		if err != nil {
			t.Fatal(err)
		}
		rows = append(rows, hgrmRow{int64(v), cum})
	}
	if !sawHeader || len(rows) == 0 {
		t.Fatal("hgrm has no header or no rows")
	}
	return rows
}

func valueFromHgrm(rows []hgrmRow, p float64, total uint64) int64 {
	threshold := uint64(math.Ceil(p / 100 * float64(total)))
	if threshold < 1 {
		threshold = 1
	}
	if threshold > total {
		threshold = total
	}
	for _, row := range rows {
		if row.cum >= threshold {
			return row.value
		}
	}
	return rows[len(rows)-1].value
}
