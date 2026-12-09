package hostinfo

import (
	"bufio"
	"bytes"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"
)

// CPUSampler reports the busiest allowed CPU since the previous call.
// root is a filesystem root so tests can pass a fixture tree; empty reads the host.
// Without /proc/stat (macOS) it reports this process's CPU time divided by GOMAXPROCS.
// It is safe for concurrent use.
type CPUSampler struct {
	mu      sync.Mutex // every call moves the baseline, so callers must not interleave
	root    string
	useProc bool
	prev    map[int]cpuTimes
	allowed map[int]struct{} // nil means every CPU in /proc/stat

	procStart time.Time
	procCPU   time.Duration
	procInit  bool
}

type cpuTimes struct {
	idle  uint64
	total uint64
}

// NewCPUSampler reads affinity once. A later change to the affinity mask is ignored.
func NewCPUSampler(root string) *CPUSampler {
	s := &CPUSampler{root: root}
	stat := s.path("proc", "stat")
	if _, err := os.Stat(stat); err == nil {
		s.useProc = true
		s.allowed = parseAllowed(s.path("proc", "self", "status"))
	}
	return s
}

// MaxBusyPct is the busiest allowed CPU, 0–100 and above if a CPU was saturated
// for more than the wall interval. The first call returns 0; it only stores a baseline.
func (s *CPUSampler) MaxBusyPct() float64 {
	pct, _ := s.BusyPct()
	return pct
}

// BusyPct distinguishes a measured zero from a missing comparison sample.
func (s *CPUSampler) BusyPct() (float64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.useProc {
		return s.procPct()
	}
	return s.processPct()
}

func (s *CPUSampler) path(parts ...string) string {
	if s.root == "" {
		return "/" + filepath.Join(parts...)
	}
	all := append([]string{s.root}, parts...)
	return filepath.Join(all...)
}

func (s *CPUSampler) procPct() (float64, bool) {
	cur, err := parseStat(s.path("proc", "stat"))
	if err != nil || s.prev == nil {
		s.prev = cur
		return 0, false
	}
	max := 0.0
	measured := false
	for id, now := range cur {
		if s.allowed != nil {
			if _, ok := s.allowed[id]; !ok {
				continue
			}
		}
		was, ok := s.prev[id]
		if !ok || now.total <= was.total {
			continue
		}
		dt := now.total - was.total
		measured = true
		idle := uint64(0)
		if now.idle > was.idle {
			idle = now.idle - was.idle
		}
		busy := dt - idle
		if busy > dt {
			busy = dt
		}
		pct := float64(busy) / float64(dt) * 100
		if pct > max {
			max = pct
		}
	}
	s.prev = cur
	return max, measured
}

func (s *CPUSampler) processPct() (float64, bool) {
	now := time.Now()
	cpu, ok := selfCPU()
	if !ok {
		s.procInit = false
		return 0, false
	}
	if !s.procInit {
		s.procInit = true
		s.procStart = now
		s.procCPU = cpu
		return 0, false
	}
	wall := now.Sub(s.procStart)
	used := cpu - s.procCPU
	s.procStart = now
	s.procCPU = cpu
	if wall <= 0 || used < 0 {
		return 0, false
	}
	n := runtime.GOMAXPROCS(0)
	if n < 1 {
		n = 1
	}
	return float64(used) / float64(wall) / float64(n) * 100, true
}

func selfCPU() (time.Duration, bool) {
	var r syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &r); err != nil {
		return 0, false
	}
	return time.Duration(r.Utime.Nano()) + time.Duration(r.Stime.Nano()), true
}

func parseStat(path string) (map[int]cpuTimes, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	out := make(map[int]cpuTimes)
	sc := bufio.NewScanner(bytes.NewReader(data))
	for sc.Scan() {
		f := strings.Fields(sc.Text())
		if len(f) < 5 || !strings.HasPrefix(f[0], "cpu") || f[0] == "cpu" {
			continue
		}
		id, err := strconv.Atoi(f[0][3:])
		if err != nil {
			continue
		}
		var total, idle uint64
		for i := 1; i < len(f); i++ {
			v, err := strconv.ParseUint(f[i], 10, 64)
			if err != nil {
				continue
			}
			total += v
			if i == 4 || i == 5 { // idle and iowait
				idle += v
			}
		}
		out[id] = cpuTimes{idle: idle, total: total}
	}
	return out, sc.Err()
}

func parseAllowed(path string) map[int]struct{} {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil
	}
	for _, line := range strings.Split(string(data), "\n") {
		const key = "Cpus_allowed_list:"
		if !strings.HasPrefix(line, key) {
			continue
		}
		return parseCPUList(strings.TrimSpace(line[len(key):]))
	}
	return nil
}

func parseCPUList(s string) map[int]struct{} {
	out := make(map[int]struct{})
	if s == "" {
		return nil
	}
	for _, part := range strings.Split(s, ",") {
		part = strings.TrimSpace(part)
		loHi := strings.Split(part, "-")
		lo, err := strconv.Atoi(loHi[0])
		if err != nil {
			continue
		}
		hi := lo
		if len(loHi) == 2 {
			hi, err = strconv.Atoi(loHi[1])
			if err != nil {
				continue
			}
		}
		for n := lo; n <= hi; n++ {
			out[n] = struct{}{}
		}
	}
	if len(out) == 0 {
		return nil
	}
	return out
}
