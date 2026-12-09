package hostinfo

import (
	"context"
	"os"
	"path/filepath"
	"testing"
)

// Spec 0006 criteria 29 and 30 (NFR-004, NFR-005, NFR-010).
func TestLinuxProcFixture(t *testing.T) {
	root := t.TempDir()
	for path, data := range map[string]string{
		"proc/42/stat":      "42 (proxy ) listener) S 1 42 42 0 -1 0 0 0 0 0 32 16 0 0 20 0 1 0 314 65536 256\n",
		"proc/42/status":    "Name:\tproxy\nState:\tS\nVmRSS:\t1536 kB\n",
		"proc/42/fd/0":      "",
		"proc/42/fd/1":      "",
		"proc/42/limits":    "Limit Soft Limit Hard Limit Units\nMax open files 4096 8192 files\n",
		"proc/net/netstat":  "TcpExt: SyncookiesSent ListenOverflows ListenDrops\nTcpExt: 9 14 18\n",
		"proc/net/sockstat": "sockets: used 111\nTCP: inuse 80 orphan 2 tw 29 alloc 105 mem 4\n",
	} {
		file := filepath.Join(root, path)
		if err := os.MkdirAll(filepath.Dir(file), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(file, []byte(data), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	first := SampleProc(root, 42, nil)
	if !first.RSSOK || first.RSS != 1572864 || !first.FDsOK || first.FDs != 2 || first.CPUOK {
		t.Fatalf("first sample: %+v", first)
	}
	second := SampleProc(root, 42, &first)
	if !second.CPUOK || second.CPUPct != 0 {
		t.Fatalf("idle CPU measurement: %+v", second)
	}
	if got := ProcessNofile(root, 42); got == nil || got.Soft != "4096" || got.Hard != "8192" {
		t.Fatalf("limits: %+v", got)
	}
	if got, ok := ListenOverflows(root, 0); !ok || got != 14 {
		t.Fatalf("listen overflows: %d %t", got, ok)
	}
	if got, ok := TimeWait(root, 0); !ok || got != 29 {
		t.Fatalf("TIME-WAIT: %d %t", got, ok)
	}
	if sample := SampleProc(t.TempDir(), 42, nil); sample.CPUOK || sample.RSSOK || sample.FDsOK || sample.Missing {
		t.Fatalf("sample without procfs: %+v", sample)
	}
}

// Spec 0006 criterion 29 (NFR-005).
func TestLinuxSysctlFixture(t *testing.T) {
	root := t.TempDir()
	path := filepath.Join(root, "proc/sys/net/core/somaxconn")
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte("8192\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	got := captureSysctl(context.Background(), root, "linux")
	if got["net.core.somaxconn"] != uint64(8192) || len(got) != 1 {
		t.Fatalf("sysctls: %v", got)
	}
}
