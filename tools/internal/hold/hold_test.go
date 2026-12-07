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

func TestJudge(t *testing.T) {
	capN := 50
	cfg := Config{ExpectCap: &capN, HandshakeP99: time.Second, EchoP99: 100 * time.Millisecond, LagP99: 10 * time.Millisecond}
	row := results.SummaryRow{Scheduled: 60, Established: 50, Rejected: 10}
	pass, valid, notes := judge(cfg, row, 0, 0, 0, false, false, false, false, false, true, true)
	if !pass || !valid || notes != "" {
		t.Fatalf("cap pass=%t valid=%t notes=%q", pass, valid, notes)
	}
	cfg.ExpectCap = nil
	pass, _, notes = judge(cfg, row, 0, 0, 0, false, false, false, false, false, true, true)
	if pass || notes != "P1 unknown" {
		t.Fatalf("unexpected rejects pass=%t notes=%q", pass, notes)
	}
	row = results.SummaryRow{Scheduled: 1, Established: 1, PayloadMismatch: 1}
	pass, _, notes = judge(cfg, row, 0, 0, 0, false, false, false, false, false, true, true)
	if pass || notes != "P3 unknown" {
		t.Fatalf("mismatch pass=%t notes=%q", pass, notes)
	}
	row = results.SummaryRow{Scheduled: 1, Established: 1}
	pass, valid, notes = judge(cfg, row, 2*time.Second, 0, 0, false, false, false, false, false, true, true)
	if pass || notes != "P5 unknown" {
		t.Fatalf("slow pass=%t notes=%q", pass, notes)
	}
	pass, _, notes = judge(cfg, row, 0, 0, 0, false, false, false, false, false, true, false)
	if pass || notes != "P6 unknown" {
		t.Fatalf("silent echo pass=%t notes=%q", pass, notes)
	}
	pass, valid, notes = judge(cfg, row, 0, 0, time.Second, true, false, false, false, false, true, true)
	if !pass || valid || notes != "P7" {
		t.Fatalf("lag pass=%t valid=%t notes=%q", pass, valid, notes)
	}
	pass, valid, notes = judge(cfg, row, 0, 0, 0, false, true, false, false, false, true, true)
	if !pass || valid || notes != "no-reference" {
		t.Fatalf("ref pass=%t valid=%t notes=%q", pass, valid, notes)
	}
	row = results.SummaryRow{Scheduled: 2, Established: 1, FailOther: 1}
	pass, valid, notes = judge(cfg, row, 0, 0, 0, false, false, false, false, true, true, true)
	if !pass || valid || notes != "gen-emfile" {
		t.Fatalf("emfile pass=%t valid=%t notes=%q", pass, valid, notes)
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
		Payload: 64, Interval: 20 * time.Millisecond, Reps: 1, Out: dir, Commit: "test",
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
	if row["notes"] != "rampdown-timeout 2" || row["pass"] != "true" {
		t.Fatalf("row %v", row)
	}
}
