package main

import (
	"context"
	"flag"
	"fmt"
	"io"
	"math"
	"net"
	"slices"
	"strconv"
	"strings"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hold"
	"github.com/urielsv/ProxySOCKS5/tools/internal/socks5c"
)

func runMode(ctx context.Context, args []string, stdout, stderr io.Writer, getenv func(string) string) int {
	if passwordOnCommandLine(args) {
		fmt.Fprintln(stderr, "-pass is not a flag; set LOADGEN_PASS")
		return 3
	}
	fs := flag.NewFlagSet("run", flag.ContinueOnError)
	fs.SetOutput(stderr)
	mode := fs.String("mode", "", "hold, bulk-down, bulk-up, rr or churn")
	proxy := fs.String("proxy", "", "SOCKS proxy address")
	direct := fs.Bool("direct", false, "connect straight to the destinations")
	dest := fs.String("dest", "", "destination HOST:PORT list, comma-separated")
	src := fs.String("src", "", "local bind addresses, comma-separated")
	testName := fs.String("test", "", "test name recorded in the run id")
	variant := fs.String("variant", "", "variant name")
	out := fs.String("out", "", "run directory")
	reps := fs.Int("reps", 1, "repetitions of the ramp")
	rest := fs.Duration("rest", 5*time.Second, "minimum pause between repetitions, then until TIME-WAIT drains")
	levelRest := fs.Duration("level-rest", 0, "minimum pause between bulk, rr or churn points, then until TIME-WAIT drains")
	seed := fs.Int64("seed", 1, "phase seed")
	proxyPID := fs.Int("proxy-pid", 0, "proxy process ID for telemetry")
	mockStats := fs.String("mock-stats", "", "mock stats addresses, comma-separated")
	reference := fs.String("reference", "", "summary.csv of the direct pass")
	target := fs.Int("target", 0, "sessions in the last planned step")
	step := fs.Int("step", 0, "session step; defaults to target")
	openRate := fs.Float64("open-rate", 0, "new sessions per second")
	stepHold := fs.Duration("step-hold", 30*time.Second, "time each step stays open")
	cont := fs.Bool("continue", false, "keep adding steps after the target until one fails")
	expectCap := fs.Int("expect-cap", -1, "expected simultaneous cap; -1 means unset")
	payloadN := fs.Int("payload", 64, "echo frame size")
	interval := fs.Duration("interval", 10*time.Second, "heartbeat interval")
	durationStr := fs.String("duration", "0s", "one level for this long; 0s runs the ramp; inf until cancelled")
	handshake := fs.Duration("handshake-p99", time.Second, "P5 threshold")
	echo := fs.Duration("echo-p99", 100*time.Millisecond, "P6 threshold")
	lag := fs.Duration("lag-p99", 10*time.Millisecond, "schedule-lag validity threshold")
	coreMax := fs.Float64("core-max", 80, "generator and mock CPU ceiling")
	refRatio := fs.Float64("ref-ratio", 1.5, "minimum direct-to-proxied bulk goodput ratio")
	sessions := fs.String("sessions", "", "ascending session counts for bulk and rr")
	rates := fs.String("rates", "", "ascending opens per second for churn")
	warmup := fs.Duration("warmup", 10*time.Second, "discarded bulk warmup")
	sustain := fs.Duration("sustain", 60*time.Second, "bulk or rr measurement window")
	perRate := fs.Duration("per-rate", 10*time.Second, "churn window per rate")
	probe := fs.String("probe", "", "bulk probe echo destination HOST:PORT")
	verify := fs.Bool("verify", false, "validate the bulk-down source stream")
	size := fs.Int("size", 64, "rr transaction size in bytes")
	rrRate := fs.Float64("rate-per-session", 0, "rr transactions per second per session")
	if err := fs.Parse(args); err != nil {
		return 3
	}
	switch *mode {
	case "hold", "bulk-down", "bulk-up", "rr", "churn":
	default:
		fmt.Fprintf(stderr, "unknown mode %q\n%s\n", *mode, usage)
		return 3
	}
	if *proxyPID < 0 || (*direct && *proxyPID != 0) || !(*coreMax > 0 && *coreMax <= 100) || !(*refRatio >= 1 && !math.IsInf(*refRatio, 0)) || *lag <= 0 {
		fmt.Fprintln(stderr, "invalid proxy PID or validity threshold")
		return 3
	}
	var statsAddrs []string
	if *mockStats != "" {
		for _, addr := range strings.Split(*mockStats, ",") {
			addr = strings.TrimSpace(addr)
			host, port, err := net.SplitHostPort(addr)
			n, portErr := strconv.ParseUint(port, 10, 16)
			if err != nil || host == "" || portErr != nil || n == 0 {
				fmt.Fprintln(stderr, "-mock-stats requires HOST:PORT addresses")
				return 3
			}
			if slices.Contains(statsAddrs, addr) {
				fmt.Fprintln(stderr, "-mock-stats contains a duplicate address")
				return 3
			}
			statsAddrs = append(statsAddrs, addr)
		}
	}
	if *direct == (*proxy != "") {
		fmt.Fprintln(stderr, "run needs exactly one of -proxy and -direct")
		return 3
	}
	dests, err := parseDests(*dest)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 3
	}
	srcs, err := parseSrcs(*src)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 3
	}
	dur, err := parseRunDuration(*durationStr)
	if err != nil {
		fmt.Fprintln(stderr, "-duration must be a duration, 0s or inf")
		return 3
	}
	user := getenv("LOADGEN_USER")
	pass := getenv("LOADGEN_PASS")
	if user == "" || pass == "" {
		fmt.Fprintln(stderr, "LOADGEN_USER and LOADGEN_PASS are required")
		return 3
	}
	if *step == 0 {
		*step = *target
	}
	var capPtr *int
	if *expectCap >= 0 {
		n := *expectCap
		capPtr = &n
	}
	proxyAddr := ""
	if !*direct {
		proxyAddr = *proxy
	}
	cfg := hold.Config{
		Mode: *mode, Warmup: *warmup, Sustain: *sustain, PerRate: *perRate,
		Verify: *verify, RRRate: *rrRate,
		Proxy: proxyAddr, ProxyPID: *proxyPID, MockStats: statsAddrs, Dests: dests, Srcs: srcs, User: user, Pass: pass,
		Target: *target, Step: *step, OpenRate: *openRate, StepHold: *stepHold,
		Duration: dur, Continue: *cont, ExpectCap: capPtr, Payload: *payloadN,
		Interval: *interval, Reps: *reps, Rest: *rest, LevelRest: *levelRest, Seed: *seed,
		Test: *testName, Variant: *variant, Out: *out, Reference: *reference,
		HandshakeP99: *handshake, EchoP99: *echo, LagP99: *lag,
		CoreMax: *coreMax, RefRatio: *refRatio,
	}
	if fs.NArg() != 0 {
		fmt.Fprintln(stderr, "unexpected positional arguments")
		return 3
	}
	switch cfg.Mode {
	case "bulk-down", "bulk-up", "rr":
		cfg.Levels, err = increasingInts(*sessions)
		if err == nil && cfg.Mode != "rr" {
			var probes []socks5c.Dest
			probes, err = parseDests(*probe)
			if err != nil || len(probes) != 1 {
				err = fmt.Errorf("bulk modes need one -probe HOST:PORT")
			} else {
				cfg.Probe = probes[0]
			}
		}
		if cfg.Mode == "rr" {
			cfg.Payload = *size
		}
	case "churn":
		cfg.Levels, err = increasingInts(*rates)
	}
	if err != nil {
		fmt.Fprintln(stderr, "-sessions/-rates:", err)
		return 3
	}
	code, msg := hold.Run(ctx, cfg)
	if cfg.Mode == "churn" && code != 3 {
		fmt.Fprintln(stdout, msg)
		msg = ""
	}
	if msg != "" {
		fmt.Fprintln(stderr, msg)
	}
	return code
}

func passwordOnCommandLine(args []string) bool {
	for _, a := range args {
		if a == "-pass" || a == "--pass" || strings.HasPrefix(a, "-pass=") || strings.HasPrefix(a, "--pass=") {
			return true
		}
	}
	return false
}

func parseRunDuration(s string) (time.Duration, error) {
	switch s {
	case "inf":
		return -1, nil
	case "0":
		return 0, nil
	default:
		return time.ParseDuration(s)
	}
}

func parseDests(s string) ([]socks5c.Dest, error) {
	if s == "" {
		return nil, fmt.Errorf("run needs -dest")
	}
	var out []socks5c.Dest
	for _, part := range strings.Split(s, ",") {
		host, port, err := splitDest(strings.TrimSpace(part))
		if err != nil {
			return nil, err
		}
		out = append(out, socks5c.Dest{ATYP: inferATYP(host), Host: host, Port: port})
	}
	return out, nil
}

func parseSrcs(s string) ([]*net.TCPAddr, error) {
	if s == "" {
		return nil, nil
	}
	var out []*net.TCPAddr
	for _, part := range strings.Split(s, ",") {
		addr, err := net.ResolveTCPAddr("tcp", strings.TrimSpace(part))
		if err != nil {
			return nil, fmt.Errorf("src: %w", err)
		}
		out = append(out, addr)
	}
	return out, nil
}

func increasingInts(raw string) ([]int, error) {
	var out []int
	last := 0
	for _, value := range strings.Split(raw, ",") {
		n, err := strconv.ParseUint(strings.TrimSpace(value), 10, 31)
		if err != nil || int(n) <= last {
			return nil, fmt.Errorf("expected increasing positive integers")
		}
		last = int(n)
		out = append(out, last)
	}
	return out, nil
}
