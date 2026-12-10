package hold

import (
	"context"
	"encoding/csv"
	"io"
	"net"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/results"
	"github.com/urielsv/ProxySOCKS5/tools/internal/socks5c"
)

func TestLevelListStopsOnTheTarget(t *testing.T) {
	got := levelList(Config{Target: 500, Step: 200})
	want := []int{200, 400, 500}
	if len(got) != len(want) {
		t.Fatalf("levels %v", got)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("levels %v", got)
		}
	}
	one := levelList(Config{Target: 200, Step: 200, Duration: time.Second})
	if len(one) != 1 || one[0] != 200 {
		t.Fatalf("duration levels %v", one)
	}
}

func TestBudgetReportsBothLimits(t *testing.T) {
	code, msg := budget(50, 1, 1, false, 100, 200, false, 0, 0)
	if code != 3 || !strings.Contains(msg, "100") || !strings.Contains(msg, "200") || !strings.Contains(msg, "114") {
		t.Fatalf("nofile code %d msg %q", code, msg)
	}
	code, msg = budget(10, 1, 1, false, 10_000, 10_000, true, 1000, 1005)
	if code != 3 || !strings.Contains(msg, "1000") || !strings.Contains(msg, "1005") || !strings.Contains(msg, "sessions per pair 10") {
		t.Fatalf("ports code %d msg %q", code, msg)
	}
	if code, msg = budget(10, 1, 1, false, 10_000, 10_000, false, 0, 0); code != 0 {
		t.Fatalf("unknown ports should pass, code %d %s", code, msg)
	}
}

func TestBudgetProxiedCountsEachSide(t *testing.T) {
	// -direct with 2 sources and 2 destinations: 6 per (src, dest) pair fits 6 ports.
	if code, msg := budget(12, 2, 2, false, 10_000, 10_000, true, 1000, 1005); code != 0 {
		t.Fatalf("direct code %d msg %q", code, msg)
	}
	// Proxied, all 12 go to the proxy from 2 sources and to 4 destinations: 6 and 3 fit.
	if code, msg := budget(12, 2, 4, true, 10_000, 10_000, true, 1000, 1005); code != 0 {
		t.Fatalf("proxied fit code %d msg %q", code, msg)
	}
	// One source to the proxy: 12 > 6.
	code, msg := budget(12, 1, 4, true, 10_000, 10_000, true, 1000, 1005)
	if code != 3 || !strings.Contains(msg, "per source to the proxy 12") {
		t.Fatalf("proxied src code %d msg %q", code, msg)
	}
	// Enough sources, one destination from the proxy: 12 > 6.
	code, msg = budget(12, 4, 1, true, 10_000, 10_000, true, 1000, 1005)
	if code != 3 || !strings.Contains(msg, "per destination from the proxy 12") {
		t.Fatalf("proxied dest code %d msg %q", code, msg)
	}
}

// Spec 0006 criterion 24 (NFR-004, NFR-010).
func TestFirstFailure(t *testing.T) {
	capN := 50
	for _, tc := range []struct {
		name, want string
		row        results.SummaryRow
		cap        *int
		hand       time.Duration
		echo       bool
	}{
		{"expected rejects", "", results.SummaryRow{Scheduled: 60, Established: 50, Rejected: 10}, &capN, 0, true},
		{"unexpected rejects", "P1", results.SummaryRow{Scheduled: 60, Established: 50, Rejected: 10}, nil, 0, true},
		{"mismatch", "P3", results.SummaryRow{Scheduled: 1, Established: 1, PayloadMismatch: 1}, nil, 0, true},
		{"slow handshake", "P5", results.SummaryRow{Scheduled: 1, Established: 1}, nil, 2 * time.Second, true},
		{"silent echo", "P6", results.SummaryRow{Scheduled: 1, Established: 1}, nil, 0, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			cfg := Config{ExpectCap: tc.cap, HandshakeP99: time.Second, EchoP99: 100 * time.Millisecond}
			if got := firstFailure(cfg, tc.row, tc.hand, 0, true, tc.echo); got != tc.want {
				t.Fatalf("failure = %q, want %q", got, tc.want)
			}
		})
	}
}

func TestRampDownEndsWhenThePeerIgnoresFIN(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	release := make(chan struct{})
	t.Cleanup(func() {
		close(release)
		_ = ln.Close()
	})
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			go func() {
				defer c.Close()
				_, _ = io.Copy(c, c)
				// Echo until our FIN, then keep the socket open.
				<-release
			}()
		}
	}()
	port := ln.Addr().(*net.TCPAddr).Port
	dir := t.TempDir()
	cfg := Config{
		Dests:  []socks5c.Dest{{ATYP: 1, Host: "127.0.0.1", Port: uint16(port)}},
		Target: 2, Step: 2, OpenRate: 50, Duration: 100 * time.Millisecond,
		Payload: 64, Interval: 20 * time.Millisecond, Reps: 1, Out: dir, Commit: "test", Test: "smoke",
		HandshakeP99: time.Second, EchoP99: time.Second, LagP99: time.Hour,
		DialTimeout: 200 * time.Millisecond,
	}
	type result struct {
		code int
		msg  string
	}
	done := make(chan result, 1)
	go func() {
		code, msg := Run(context.Background(), cfg)
		done <- result{code, msg}
	}()
	var got result
	select {
	case got = <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("ramp-down hung on a peer that never closes")
	}
	if got.code != 0 {
		t.Fatalf("code %d msg %s", got.code, got.msg)
	}
	f, err := os.Open(filepath.Join(dir, "summary.csv"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	recs, err := csv.NewReader(f).ReadAll()
	if err != nil || len(recs) != 2 {
		t.Fatalf("summary %v err %v", recs, err)
	}
	row := map[string]string{}
	for i, name := range recs[0] {
		row[name] = recs[1][i]
	}
	if !strings.HasSuffix(row["notes"], "rampdown-timeout 2") || row["pass"] != "true" {
		t.Fatalf("row %v", row)
	}
}

// 0006 criterion 34: rest at least the minimum, then until TIME-WAIT is within 1 % of its baseline.
func TestRestWaitsForTimeWaitToDrain(t *testing.T) {
	cases := []struct {
		name    string
		counts  []int
		ok      bool
		minimum time.Duration
		want    time.Duration
	}{
		{"drained at once", []int{100}, true, 5 * time.Second, 5 * time.Second},
		{"drains after three polls", []int{900, 500, 200, 101}, true, 5 * time.Second, 8 * time.Second},
		{"never drains", []int{5000}, true, 5 * time.Second, 120 * time.Second},
		{"platform without a count", []int{0}, false, 5 * time.Second, 5 * time.Second},
		{"small baseline allows one socket", []int{1}, true, 0, 0},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			var slept time.Duration
			polls := 0
			sample := func() (int, bool) {
				n := tc.counts[min(polls, len(tc.counts)-1)]
				polls++
				return n, tc.ok
			}
			sleep := func(_ context.Context, d time.Duration) bool {
				slept += d
				return true
			}
			baseline := 100
			if tc.name == "small baseline allows one socket" {
				baseline = 0
			}
			restUntilDrained(context.Background(), tc.minimum, baseline, sample, sleep)
			if slept != tc.want {
				t.Fatalf("slept %v, want %v", slept, tc.want)
			}
		})
	}
}

func TestRestStopsWhenCancelled(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	calls := 0
	sleep := func(ctx context.Context, d time.Duration) bool {
		calls++
		return ctx.Err() == nil
	}
	restUntilDrained(ctx, 5*time.Second, 0, func() (int, bool) { return 5000, true }, sleep)
	if calls != 1 {
		t.Fatalf("sleep called %d times after cancel", calls)
	}
}
