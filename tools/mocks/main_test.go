package main

import "testing"

func TestParseArgsCommaAndDefaults(t *testing.T) {
	cfg, err := parseArgs([]string{"-echo", "127.0.0.1:1, 127.0.0.1:2", "-buf", "128"})
	if err != nil {
		t.Fatal(err)
	}
	if len(cfg.Echo) != 2 || cfg.Echo[0] != "127.0.0.1:1" || cfg.Echo[1] != "127.0.0.1:2" {
		t.Fatalf("echo = %v", cfg.Echo)
	}
	if cfg.Buf != 128 {
		t.Fatalf("buf = %d", cfg.Buf)
	}
	if cfg.SlowRate != 1024 || cfg.SlowDelay.String() != "2s" {
		t.Fatalf("slow defaults = %d %s", cfg.SlowRate, cfg.SlowDelay)
	}
}

func TestParseArgsRequiresAnAddress(t *testing.T) {
	if _, err := parseArgs(nil); err == nil {
		t.Fatal("expected an error")
	}
}

func TestParseArgsRejectsBadDuration(t *testing.T) {
	if _, err := parseArgs([]string{"-echo", ":1", "-slow-delay", "nope"}); err == nil {
		t.Fatal("expected an error")
	}
}
