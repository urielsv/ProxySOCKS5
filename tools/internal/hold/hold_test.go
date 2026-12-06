package hold

import (
	"strings"
	"testing"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/results"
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
	code, msg := budget(50, 1, 1, 100, 200, false, 0, 0)
	if code != 3 || !strings.Contains(msg, "100") || !strings.Contains(msg, "200") || !strings.Contains(msg, "114") {
		t.Fatalf("nofile code %d msg %q", code, msg)
	}
	code, msg = budget(10, 1, 1, 10_000, 10_000, true, 1000, 1005)
	if code != 3 || !strings.Contains(msg, "1000") || !strings.Contains(msg, "1005") || !strings.Contains(msg, "sessions per pair 10") {
		t.Fatalf("ports code %d msg %q", code, msg)
	}
	if code, msg = budget(10, 1, 1, 10_000, 10_000, false, 0, 0); code != 0 {
		t.Fatalf("unknown ports should pass, code %d %s", code, msg)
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
	_, valid, notes = judge(cfg, row, 0, 0, 0, false, false, false, false, true, true, true)
	if valid || notes != "gen-emfile" {
		t.Fatalf("emfile valid=%t notes=%q", valid, notes)
	}
}
