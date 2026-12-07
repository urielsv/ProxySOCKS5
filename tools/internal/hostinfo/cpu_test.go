package hostinfo

import (
	"math"
	"os"
	"path/filepath"
	"sync"
	"testing"
)

func TestMaxBusyPctUsesBusiestAllowedCPU(t *testing.T) {
	root := t.TempDir()
	proc := filepath.Join(root, "proc")
	if err := os.MkdirAll(filepath.Join(proc, "self"), 0o755); err != nil {
		t.Fatal(err)
	}
	stat := filepath.Join(proc, "stat")
	status := filepath.Join(proc, "self", "status")
	// Only cpu1 is allowed. cpu0 is busier and must be ignored.
	write := func(body string) {
		t.Helper()
		if err := os.WriteFile(stat, []byte(body), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(status, []byte("Name:\tmocks\nCpus_allowed_list:\t1\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	write("cpu  0 0 0 0 0 0 0 0 0 0\ncpu0 100 0 0 0 0 0 0 0 0 0\ncpu1 0 0 0 100 0 0 0 0 0 0\n")
	s := NewCPUSampler(root)
	if got := s.MaxBusyPct(); got != 0 {
		t.Fatalf("baseline = %v, want 0", got)
	}
	// cpu1: +50 user on +100 total → 50%. cpu0 would be 100% and is not allowed.
	write("cpu  0 0 0 0 0 0 0 0 0 0\ncpu0 200 0 0 0 0 0 0 0 0 0\ncpu1 50 0 0 150 0 0 0 0 0 0\n")
	got := s.MaxBusyPct()
	if math.Abs(got-50) > 0.01 {
		t.Fatalf("busy = %v, want 50", got)
	}
}

func TestMaxBusyPctAllCPUsWhenAffinityMissing(t *testing.T) {
	root := t.TempDir()
	if err := os.MkdirAll(filepath.Join(root, "proc"), 0o755); err != nil {
		t.Fatal(err)
	}
	stat := filepath.Join(root, "proc", "stat")
	write := func(body string) {
		t.Helper()
		if err := os.WriteFile(stat, []byte(body), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	write("cpu0 0 0 0 100 0 0 0 0\ncpu1 0 0 0 100 0 0 0 0\n")
	s := NewCPUSampler(root)
	if got := s.MaxBusyPct(); got != 0 {
		t.Fatalf("baseline = %v, want 0", got)
	}
	write("cpu0 25 0 0 175 0 0 0 0\ncpu1 75 0 0 125 0 0 0 0\n")
	got := s.MaxBusyPct()
	if math.Abs(got-75) > 0.01 {
		t.Fatalf("busy = %v, want 75", got)
	}
}

func TestRaiseNofileReachesHardLimit(t *testing.T) {
	soft, hard, err := RaiseNofile()
	if err != nil {
		t.Fatal(err)
	}
	if soft != hard {
		t.Fatalf("soft %d, hard %d", soft, hard)
	}
	if hard == 0 {
		t.Fatal("hard limit is 0")
	}
}

// The mocks stats listener samples from one goroutine per connection.
func TestMaxBusyPctConcurrentCalls(t *testing.T) {
	s := NewCPUSampler("")
	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for j := 0; j < 50; j++ {
				_ = s.MaxBusyPct()
			}
		}()
	}
	wg.Wait()
}
