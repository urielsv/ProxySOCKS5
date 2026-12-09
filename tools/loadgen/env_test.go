package main

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"testing"
)

// Spec 0006 criterion 29 (NFR-005, NFR-023).
func TestEnvCapturesSettingsAndGeneratorLimits(t *testing.T) {
	dir := t.TempDir()
	settings, out := filepath.Join(dir, "settings.txt"), filepath.Join(dir, "env.json")
	if err := os.WriteFile(settings, []byte("max-clients 4096\nno-auth off\n"), 0o600); err != nil {
		t.Fatal(err)
	}
	var stdout, stderr bytes.Buffer
	if code := run([]string{"env", "-out", out, "-settings", settings, "-profile", "release", "-topology", "single-host"}, &stdout, &stderr, envPass); code != 0 {
		t.Fatalf("status %d: %s", code, &stderr)
	}
	data, err := os.ReadFile(out)
	if err != nil {
		t.Fatal(err)
	}
	var got struct {
		Proxy struct {
			BuildProfile string `json:"build_profile"`
			Settings     map[string]any
		}
		Generator struct {
			Nofile map[string]any `json:"rlimit_nofile"`
		}
		Host struct{ OS, Kernel string }
	}
	if err := json.Unmarshal(data, &got); err != nil {
		t.Fatal(err)
	}
	if got.Proxy.Settings["max_clients"] != float64(4096) || got.Proxy.Settings["no_auth"] != false || got.Proxy.BuildProfile != "release" ||
		got.Generator.Nofile["soft"] == nil || got.Host.OS != runtime.GOOS || got.Host.Kernel == "" {
		t.Fatalf("incomplete capture: %s", data)
	}
}
