package hostinfo

import (
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"
)

// ProcSample keeps unavailable measurements distinct from measured zeroes.
type ProcSample struct {
	CPUPct                       float64
	RSS                          uint64
	FDs                          int
	CPUOK, RSSOK, FDsOK, Missing bool
	ticks, start                 uint64
	at                           time.Time
}

// SampleProc reads one Linux process. Linux exports stat CPU time in USER_HZ (100).
func SampleProc(root string, pid int, prev *ProcSample) ProcSample {
	var sample ProcSample
	if pid <= 0 {
		return sample
	}
	proc := filepath.Join(rootDir(root), "proc")
	dir := filepath.Join(proc, strconv.Itoa(pid))
	data, err := os.ReadFile(filepath.Join(dir, "stat"))
	if err == nil {
		// The command name may contain spaces and closing parentheses.
		if end := strings.LastIndexByte(string(data), ')'); end >= 0 {
			fields := strings.Fields(string(data[end+1:]))
			if len(fields) > 19 {
				user, userErr := strconv.ParseUint(fields[11], 10, 64)
				sys, sysErr := strconv.ParseUint(fields[12], 10, 64)
				start, startErr := strconv.ParseUint(fields[19], 10, 64)
				sample.Missing = fields[0] == "Z" || fields[0] == "X"
				if userErr == nil && sysErr == nil && startErr == nil {
					sample.ticks, sample.at = user+sys, time.Now()
					sample.start = start
					if prev != nil && !prev.at.IsZero() && prev.start == start && sample.ticks >= prev.ticks {
						seconds := sample.at.Sub(prev.at).Seconds()
						if seconds > 0 {
							sample.CPUPct = float64(sample.ticks-prev.ticks) / seconds
							sample.CPUOK = true
						}
					}
				}
			}
		}
	} else if os.IsNotExist(err) {
		_, procErr := os.Stat(filepath.Join(proc, "self"))
		sample.Missing = procErr == nil
	}
	status := readText(filepath.Join(dir, "status"))
	if fields := strings.Fields(lineValue(status, "VmRSS:")); len(fields) == 2 && fields[1] == "kB" {
		kib, err := strconv.ParseUint(fields[0], 10, 64)
		if err == nil {
			sample.RSS, sample.RSSOK = kib*1024, true
		}
	}
	sample.FDs, sample.FDsOK = countFDs(filepath.Join(dir, "fd"))
	return sample
}

func countFDs(path string) (int, bool) {
	file, err := os.Open(path)
	if err != nil {
		return 0, false
	}
	defer file.Close()
	count := 0
	for {
		names, err := file.Readdirnames(256)
		count += len(names)
		if err == io.EOF {
			return count, true
		}
		if err != nil {
			return 0, false
		}
	}
}

func readText(path string) string {
	data, err := os.ReadFile(path)
	if err != nil {
		return ""
	}
	return strings.TrimSpace(string(data))
}

func lineValue(data, key string) string {
	for _, line := range strings.Split(data, "\n") {
		if value, ok := strings.CutPrefix(line, key); ok {
			return strings.TrimSpace(value)
		}
	}
	return ""
}

// ListenOverflows reads the cumulative TCP listen backlog overflow counter.
func ListenOverflows(root string, pid int) (uint64, bool) {
	lines := strings.Split(readText(netProcFile(root, pid, "netstat")), "\n")
	for i := 0; i+1 < len(lines); i++ {
		names, values := strings.Fields(lines[i]), strings.Fields(lines[i+1])
		if len(names) == 0 || len(names) != len(values) || names[0] != "TcpExt:" || values[0] != "TcpExt:" {
			continue
		}
		for j, name := range names {
			if name == "ListenOverflows" {
				n, err := strconv.ParseUint(values[j], 10, 64)
				return n, err == nil
			}
		}
	}
	return 0, false
}

// TimeWait reads the current number of TCP sockets in TIME-WAIT.
func TimeWait(root string, pid int) (int, bool) {
	fields := strings.Fields(lineValue(readText(netProcFile(root, pid, "sockstat")), "TCP:"))
	for i := 0; i+1 < len(fields); i += 2 {
		if fields[i] == "tw" {
			n, err := strconv.Atoi(fields[i+1])
			return n, err == nil && n >= 0
		}
	}
	return 0, false
}

// Use the proxy's network namespace for proxied runs, including in the lab.
func netProcFile(root string, pid int, name string) string {
	proc := filepath.Join(rootDir(root), "proc")
	if pid > 0 {
		proc = filepath.Join(proc, strconv.Itoa(pid))
	}
	return filepath.Join(proc, "net", name)
}

func rootDir(root string) string {
	if root == "" {
		return "/"
	}
	return root
}

// Nofile records the process's effective soft and hard descriptor limits.
// Linux prints unlimited as a word, which is preserved in the capture.
type Nofile struct {
	Soft string `json:"soft"`
	Hard string `json:"hard"`
}

// MarshalJSON preserves the numeric schema and Linux's "unlimited" value.
func (n Nofile) MarshalJSON() ([]byte, error) {
	return json.Marshal(map[string]any{"soft": numericValue(n.Soft), "hard": numericValue(n.Hard)})
}

func numericValue(value string) any {
	if n, err := strconv.ParseUint(value, 10, 64); err == nil {
		return n
	}
	return value
}

// ProcessNofile reads the live process's limits where available.
func ProcessNofile(root string, pid int) *Nofile {
	if pid <= 0 {
		return nil
	}
	data := readText(filepath.Join(rootDir(root), "proc", strconv.Itoa(pid), "limits"))
	fields := strings.Fields(lineValue(data, "Max open files"))
	if len(fields) < 2 {
		return nil
	}
	return &Nofile{Soft: fields[0], Hard: fields[1]}
}
