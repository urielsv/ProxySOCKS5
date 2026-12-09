package main

import (
	"bytes"
	"context"
	"encoding/csv"
	"io"
	"net"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hostinfo"
)

func TestRunUsageAndUnimplementedModes(t *testing.T) {
	var stdout, stderr bytes.Buffer
	if code := run([]string{"run"}, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("code %d", code)
	}
	stderr.Reset()
	if code := run([]string{"run", "-mode", "churn"}, &stdout, &stderr, envPass); code != 3 || !strings.Contains(stderr.String(), "not implemented") {
		t.Fatalf("churn code %d stderr %s", code, stderr.String())
	}
	stderr.Reset()
	if code := run([]string{"run", "-mode", "hold", "-dest", "127.0.0.1:9", "-out", t.TempDir()}, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("neither proxy nor direct: %d %s", code, stderr.String())
	}
	stderr.Reset()
	args := []string{"run", "-mode", "hold", "-direct", "-proxy", "127.0.0.1:1", "-dest", "127.0.0.1:9", "-out", t.TempDir()}
	if code := run(args, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("both endpoints: %d", code)
	}
	stderr.Reset()
	stdout.Reset()
	if code := run([]string{"run", "-mode", "hold", "-direct", "-dest", "127.0.0.1:9", "-out", t.TempDir(), "-pass", "s3cret-value"}, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("pass flag code %d", code)
	}
	if strings.Contains(stdout.String()+stderr.String(), "s3cret-value") {
		t.Fatalf("password echoed:\n%s%s", stdout.String(), stderr.String())
	}
}

func TestHoldPasses200Sessions(t *testing.T) {
	if soft, _, err := hostinfo.RaiseNofile(); err != nil || soft < 528 {
		t.Skipf("nofile soft %d", soft)
	}
	ln := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64})
	dir := t.TempDir()
	stdout, stderr, code := runHold(t, dir, ln.Addr().String(), false, []string{
		"-target", "200", "-step", "200", "-open-rate", "500",
		"-step-hold", "200ms", "-interval", "20ms",
		// This checks that 200 sessions pass, not latency on a shared runner.
		"-echo-p99", "1s",
	})
	if code != 0 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	rows := readSummary(t, dir)
	if len(rows) != 2 {
		t.Fatalf("summary rows %d", len(rows))
	}
	col := index(rows[0])
	if rows[1][col["sessions_established"]] != "200" || rows[1][col["pass"]] != "true" || rows[1][col["valid"]] != "true" {
		t.Fatalf("row %v", rows[1])
	}
	if rows[1][col["payload_mismatch"]] != "0" || rows[1][col["closed_unexpected"]] != "0" {
		t.Fatalf("row %v", rows[1])
	}
	if !timeseriesBytes(t, dir) {
		t.Fatal("no echoed bytes")
	}
	if _, err := os.Stat(filepath.Join(dir, "hist", "200-1-handshake.hgrm")); err != nil {
		t.Fatal(err)
	}
	assertNoSecret(t, dir, stdout, stderr)
}

func TestHoldCorruptionFailsThePoint(t *testing.T) {
	ln := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64, corrupt: true})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, ln.Addr().String(), false, []string{
		"-target", "2", "-step", "2", "-open-rate", "50", "-step-hold", "150ms", "-interval", "20ms",
	})
	if code != 1 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	row := lastSummary(t, dir)
	if row["payload_mismatch"] == "0" || row["pass"] != "false" || !strings.Contains(row["notes"], "P3") {
		t.Fatalf("row %v", row)
	}
}

func TestHoldCloseAfterReplyFailsP4(t *testing.T) {
	ln := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64, closeAfter: true})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, ln.Addr().String(), false, []string{
		"-target", "3", "-step", "3", "-open-rate", "50", "-step-hold", "150ms", "-interval", "20ms",
	})
	if code != 1 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	row := lastSummary(t, dir)
	if row["closed_unexpected"] != "3" || row["pass"] != "false" || !strings.Contains(row["notes"], "P4") {
		t.Fatalf("row %v", row)
	}
}

func TestHoldExpectCap(t *testing.T) {
	if soft, _, err := hostinfo.RaiseNofile(); err != nil || soft < 200 {
		t.Skipf("nofile soft %d", soft)
	}
	opt := socksOpt{user: "alice", pass: "s3cret-value", payload: 64, cap: 50}
	ln := listenSOCKS(t, opt)
	dir := t.TempDir()
	extra := []string{"-target", "60", "-step", "60", "-open-rate", "200", "-step-hold", "100ms", "-interval", "20ms", "-expect-cap", "50"}
	_, stderr, code := runHold(t, dir, ln.Addr().String(), false, extra)
	if code != 0 {
		t.Fatalf("with cap code %d stderr %s", code, stderr)
	}
	row := lastSummary(t, dir)
	if row["rejected_by_cap"] != "10" || row["sessions_established"] != "50" || row["pass"] != "true" {
		t.Fatalf("with cap row %v", row)
	}

	ln2 := listenSOCKS(t, opt)
	dir2 := t.TempDir()
	extra = []string{"-target", "60", "-step", "60", "-open-rate", "200", "-step-hold", "100ms", "-interval", "20ms"}
	_, stderr, code = runHold(t, dir2, ln2.Addr().String(), false, extra)
	if code != 1 {
		t.Fatalf("without cap code %d stderr %s", code, stderr)
	}
	row = lastSummary(t, dir2)
	if row["rejected_by_cap"] != "0" || row["fail_connect"] != "10" || row["pass"] != "false" {
		t.Fatalf("without cap row %v", row)
	}
}

func TestHoldDelayedReplyFailsP5(t *testing.T) {
	ln := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64, delay: 200 * time.Millisecond})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, ln.Addr().String(), false, []string{
		"-target", "1", "-step", "1", "-open-rate", "10", "-step-hold", "50ms", "-interval", "1s",
		"-handshake-p99", "30ms",
	})
	if code != 1 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	row := lastSummary(t, dir)
	if row["pass"] != "false" || !strings.Contains(row["notes"], "P5") {
		t.Fatalf("row %v", row)
	}
}

func TestHoldMissingReferenceIsInvalid(t *testing.T) {
	ln := listenEcho(t, 64)
	dir := t.TempDir()
	ref := filepath.Join(t.TempDir(), "summary.csv")
	if err := os.WriteFile(ref, []byte("run_id,point,rep,proxied,test,variant,workload,payload,sessions_target,pass,valid\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	_, stderr, code := runHold(t, dir, ln.Addr().String(), true, []string{
		"-target", "2", "-step", "2", "-open-rate", "50", "-step-hold", "120ms", "-interval", "20ms",
		"-reference", ref, "-test", "A1",
	})
	if code != 2 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	row := lastSummary(t, dir)
	if row["pass"] != "true" || row["valid"] != "false" || row["notes"] != "no-reference" {
		t.Fatalf("row %v", row)
	}
	assertNoSecret(t, dir, "", stderr)
}

func TestHoldContinueStopsOnFailure(t *testing.T) {
	ln := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64, cap: 2})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, ln.Addr().String(), false, []string{
		"-target", "2", "-step", "2", "-open-rate", "50", "-step-hold", "80ms", "-interval", "20ms", "-continue",
	})
	if code != 1 {
		t.Fatalf("code %d stderr %s", code, stderr)
	}
	rows := readSummary(t, dir)
	if len(rows) != 3 {
		t.Fatalf("rows %d", len(rows))
	}
	col := index(rows[0])
	if rows[1][col["point"]] != "2" || rows[1][col["pass"]] != "true" {
		t.Fatalf("first %v", rows[1])
	}
	if rows[2][col["point"]] != "4" || rows[2][col["pass"]] != "false" {
		t.Fatalf("second %v", rows[2])
	}
}

func TestHoldDurationInfInterrupts(t *testing.T) {
	ln := listenEcho(t, 64)
	dir := t.TempDir()
	ctx, cancel := context.WithCancel(context.Background())
	go func() {
		time.Sleep(200 * time.Millisecond)
		cancel()
	}()
	var stdout, stderr bytes.Buffer
	args := holdArgs(dir, ln.Addr().String(), true, []string{"-target", "4", "-step", "4", "-open-rate", "20", "-duration", "inf", "-interval", "30ms"})
	code := runWith(ctx, args, &stdout, &stderr, envPass)
	if code != 2 {
		t.Fatalf("code %d stderr %s", code, stderr.String())
	}
	row := lastSummary(t, dir)
	if row["notes"] != "interrupted" {
		t.Fatalf("row %v", row)
	}
}

func TestHoldPortBudget(t *testing.T) {
	lo, hi, ok := hostinfo.EphemeralPorts()
	soft, _, err := hostinfo.RaiseNofile()
	if err != nil || !ok {
		t.Skip("limits unavailable")
	}
	target := hi - lo + 2
	if soft < uint64(target+64) {
		t.Skipf("nofile %d would fail before the port check", soft)
	}
	var stderr bytes.Buffer
	args := holdArgs(t.TempDir(), "127.0.0.1:9", true, []string{
		"-target", strconv.Itoa(target), "-step", strconv.Itoa(target), "-open-rate", "10",
	})
	code := run(args, io.Discard, &stderr, envPass)
	if code != 3 || !strings.Contains(stderr.String(), "ephemeral ports") {
		t.Fatalf("code %d stderr %s", code, stderr.String())
	}
	if !strings.Contains(stderr.String(), strconv.Itoa(lo)) || !strings.Contains(stderr.String(), strconv.Itoa(hi)) {
		t.Fatalf("stderr %s", stderr.String())
	}
}

type socksOpt struct {
	user, pass string
	payload    int
	cap        int
	delay      time.Duration
	corrupt    bool
	closeAfter bool // close right after the CONNECT reply
}

func listenSOCKS(t *testing.T, opt socksOpt) net.Listener {
	t.Helper()
	var live atomic.Int32
	return listenFake(t, func(c net.Conn) {
		serveSOCKS(c, opt, &live)
	})
}

func serveSOCKS(c net.Conn, opt socksOpt, live *atomic.Int32) {
	defer c.Close()
	if opt.cap > 0 {
		n := live.Add(1)
		if int(n) > opt.cap {
			live.Add(-1)
			return
		}
		defer live.Add(-1)
	}
	_ = c.SetDeadline(time.Now().Add(3 * time.Second))
	buf := make([]byte, 2)
	if _, err := io.ReadFull(c, buf); err != nil || buf[0] != 5 {
		return
	}
	methods := make([]byte, buf[1])
	if _, err := io.ReadFull(c, methods); err != nil {
		return
	}
	if opt.delay > 0 {
		time.Sleep(opt.delay)
	}
	if _, err := c.Write([]byte{5, 2}); err != nil {
		return
	}
	hdr := make([]byte, 2)
	if _, err := io.ReadFull(c, hdr); err != nil {
		return
	}
	user := make([]byte, hdr[1])
	if _, err := io.ReadFull(c, user); err != nil {
		return
	}
	var npass [1]byte
	if _, err := io.ReadFull(c, npass[:]); err != nil {
		return
	}
	pass := make([]byte, npass[0])
	if _, err := io.ReadFull(c, pass); err != nil {
		return
	}
	if string(user) != opt.user || string(pass) != opt.pass {
		_, _ = c.Write([]byte{1, 1})
		return
	}
	if _, err := c.Write([]byte{1, 0}); err != nil {
		return
	}
	req := make([]byte, 4)
	if _, err := io.ReadFull(c, req); err != nil || req[0] != 5 {
		return
	}
	switch req[3] {
	case 1:
		if _, err := io.ReadFull(c, make([]byte, 6)); err != nil {
			return
		}
	case 4:
		if _, err := io.ReadFull(c, make([]byte, 18)); err != nil {
			return
		}
	default:
		var n [1]byte
		if _, err := io.ReadFull(c, n[:]); err != nil {
			return
		}
		if _, err := io.ReadFull(c, make([]byte, int(n[0])+2)); err != nil {
			return
		}
	}
	if _, err := c.Write([]byte{5, 0, 0, 1, 127, 0, 0, 1, 0, 1}); err != nil || opt.closeAfter {
		return
	}
	_ = c.SetDeadline(time.Time{})
	frame := make([]byte, opt.payload)
	for {
		if _, err := io.ReadFull(c, frame); err != nil {
			return
		}
		if opt.corrupt && len(frame) > 0 {
			frame[len(frame)-1] ^= 0xff
		}
		if _, err := c.Write(frame); err != nil {
			return
		}
	}
}

func listenEcho(t *testing.T, payload int) net.Listener {
	t.Helper()
	return listenFake(t, func(c net.Conn) {
		defer c.Close()
		buf := make([]byte, payload)
		for {
			if _, err := io.ReadFull(c, buf); err != nil {
				return
			}
			if _, err := c.Write(buf); err != nil {
				return
			}
		}
	})
}

func holdArgs(dir, addr string, direct bool, extra []string) []string {
	args := []string{"run", "-mode", "hold", "-dest", addr, "-out", dir,
		"-payload", "64", "-reps", "1", "-seed", "1",
		"-handshake-p99", "1s", "-echo-p99", "100ms", "-lag-p99", "1h", "-test", "smoke"}
	if direct {
		args = append(args, "-direct")
	} else {
		args = append(args, "-proxy", addr, "-dest", "127.0.0.1:9")
	}
	return append(args, extra...)
}

func runHold(t *testing.T, dir, addr string, direct bool, extra []string) (string, string, int) {
	t.Helper()
	var stdout, stderr bytes.Buffer
	code := run(holdArgs(dir, addr, direct, extra), &stdout, &stderr, envPass)
	return stdout.String(), stderr.String(), code
}

func readSummary(t *testing.T, dir string) [][]string {
	t.Helper()
	f, err := os.Open(filepath.Join(dir, "summary.csv"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	recs, err := csv.NewReader(f).ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	return recs
}

func index(header []string) map[string]int {
	out := map[string]int{}
	for i, name := range header {
		out[name] = i
	}
	return out
}

func lastSummary(t *testing.T, dir string) map[string]string {
	t.Helper()
	recs := readSummary(t, dir)
	if len(recs) < 2 {
		t.Fatalf("summary %v", recs)
	}
	col := index(recs[0])
	row := recs[len(recs)-1]
	out := map[string]string{}
	for name, i := range col {
		if i < len(row) {
			out[name] = row[i]
		}
	}
	return out
}

func timeseriesBytes(t *testing.T, dir string) bool {
	t.Helper()
	f, err := os.Open(filepath.Join(dir, "timeseries.csv"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	recs, err := csv.NewReader(f).ReadAll()
	if err != nil {
		t.Fatal(err)
	}
	col := index(recs[0])
	for _, row := range recs[1:] {
		n, _ := strconv.ParseUint(row[col["bytes_down"]], 10, 64)
		if n > 0 {
			return true
		}
	}
	return false
}

func assertNoSecret(t *testing.T, dir, stdout, stderr string) {
	t.Helper()
	const secret = "s3cret-value"
	if strings.Contains(stdout+stderr, secret) {
		t.Fatal("secret on stdio")
	}
	err := filepath.WalkDir(dir, func(path string, d os.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		b, err := os.ReadFile(path)
		if err != nil {
			return err
		}
		if strings.Contains(string(b), secret) || strings.Contains(string(b), "s3cret") {
			t.Fatalf("secret in %s", path)
		}
		return nil
	})
	if err != nil {
		t.Fatal(err)
	}
}

// Spec 0006 criterion 23 (NFR-025).
func TestHoldInvalidWhenMockCPUIsSaturated(t *testing.T) {
	echo := listenEcho(t, 64)
	stats := listenFake(t, func(c net.Conn) {
		defer c.Close()
		io.WriteString(c, "core_max_pct 95.00\n")
	})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, echo.Addr().String(), true, []string{
		"-target", "1", "-open-rate", "10", "-step-hold", "120ms", "-interval", "20ms",
		"-mock-stats", stats.Addr().String(), "-test", "A1",
	})
	row := lastSummary(t, dir)
	if code != 2 || row["valid"] != "false" || !strings.Contains(row["notes"], "P7") {
		t.Fatalf("code %d, stderr %q, row %v", code, stderr, row)
	}
}

// Spec 0006 criterion 23 (NFR-025).
func TestHoldInvalidWhenMockStatsCannotBeRead(t *testing.T) {
	echo := listenEcho(t, 64)
	stats := listenFake(t, func(c net.Conn) {
		c.Close()
	})
	dir := t.TempDir()
	_, stderr, code := runHold(t, dir, echo.Addr().String(), true, []string{
		"-target", "1", "-open-rate", "10", "-step-hold", "120ms", "-interval", "20ms",
		"-mock-stats", stats.Addr().String(), "-test", "A1",
	})
	row := lastSummary(t, dir)
	if code != 2 || row["pass"] != "true" || row["valid"] != "false" || row["notes"] != "mock-stats" {
		t.Fatalf("code %d, stderr %q, row %v", code, stderr, row)
	}
}

// Spec 0006 criteria 23 and 30 (NFR-004, NFR-010, NFR-025).
func TestHoldMatchesValidDirectReferenceAndRecordsTelemetry(t *testing.T) {
	echo := listenEcho(t, 64)
	proxy := listenSOCKS(t, socksOpt{user: "alice", pass: "s3cret-value", payload: 64})
	stats := listenFake(t, func(c net.Conn) {
		defer c.Close()
		io.WriteString(c, "core_max_pct 17.00\n")
	})
	extra := []string{
		"-target", "1", "-open-rate", "10", "-step-hold", "120ms", "-interval", "20ms",
		"-mock-stats", stats.Addr().String(), "-core-max", "100", "-test", "A1",
	}
	directDir := t.TempDir()
	if _, stderr, code := runHold(t, directDir, echo.Addr().String(), true, extra); code != 0 {
		t.Fatalf("direct status %d: %s, row %v", code, stderr, lastSummary(t, directDir))
	}
	dir := t.TempDir()
	extra = append(extra, "-reference", filepath.Join(directDir, "summary.csv"), "-proxy-pid", strconv.Itoa(os.Getpid()))
	if _, stderr, code := runHold(t, dir, proxy.Addr().String(), false, extra); code != 0 {
		t.Fatalf("proxied status %d: %s, row %v", code, stderr, lastSummary(t, dir))
	}
	f, err := os.Open(filepath.Join(dir, "timeseries.csv"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	rows, err := csv.NewReader(f).ReadAll()
	if err != nil || len(rows) < 2 {
		t.Fatalf("timeseries: %v, %v", rows, err)
	}
	col, sample := index(rows[0]), rows[len(rows)-1]
	if sample[col["mock_core_max_pct"]] != "17.00" {
		t.Fatalf("mock sample: %v", sample)
	}
	if runtime.GOOS == "linux" {
		for _, name := range []string{"proxy_fds", "proxy_cpu_pct", "proxy_rss_bytes", "listen_overflows", "timewait_sockets"} {
			if sample[col[name]] == "" {
				t.Errorf("missing telemetry column %q", name)
			}
		}
	}
}
