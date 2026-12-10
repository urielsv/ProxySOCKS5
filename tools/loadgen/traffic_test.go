package main

import (
	"bytes"
	"fmt"
	"io"
	"net"
	"strconv"
	"sync/atomic"
	"testing"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/mocksrv"
)

// Spec 0006 criteria 17 and 21 (NFR-004, NFR-006).
func TestBulkDownEqualSessions(t *testing.T) {
	m, err := mocksrv.Start(mocksrv.Config{Source: []string{"127.0.0.1:0"}, Echo: []string{"127.0.0.1:0"}, SourceRate: 32768, Buf: 1024})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(m.Close)
	dir := t.TempDir()
	var out, stderr bytes.Buffer
	code := run([]string{"run", "-mode", "bulk-down", "-direct", "-dest", m.Source[0].String(),
		"-probe", m.Echo[0].String(), "-sessions", "3", "-open-rate", "200", "-warmup", "80ms",
		"-sustain", "400ms", "-test", "smoke", "-verify", "-out", dir}, &out, &stderr, envPass)
	if code != 0 {
		t.Fatalf("exit %d: %s", code, &stderr)
	}
	row := lastSummary(t, dir)
	jain, err := strconv.ParseFloat(row["jain_index"], 64)
	if err != nil || jain < 0.95 || jain > 1 || row["goodput_bps"] == "0" || row["workload"] != "bulk-down" || row["sessions_established"] != "4" {
		t.Fatalf("unexpected measurements: %v", row)
	}
}

// Spec 0006 criterion 19 (NFR-004).
func TestChurnFindsSustainableRate(t *testing.T) {
	var attempts, live atomic.Int32
	proxy := listenFake(t, func(c net.Conn) {
		if attempts.Add(1) > 2 {
			c.Close()
			return
		}
		serveSOCKS(c, socksOpt{user: "alice", pass: "s3cret-value", payload: 64}, &live)
	})
	dir := t.TempDir()
	var out, stderr bytes.Buffer
	code := run([]string{"run", "-mode", "churn", "-proxy", proxy.Addr().String(), "-dest", "127.0.0.1:9",
		"-rates", "10,30", "-per-rate", "200ms", "-test", "smoke", "-out", dir}, &out, &stderr, envPass)
	if code != 1 || !bytes.Contains(out.Bytes(), []byte("sustainable_open_rate=10")) {
		t.Fatalf("exit %d: %q, %q", code, &out, &stderr)
	}
	if row := lastSummary(t, dir); row["pass"] != "false" || row["open_rate"] != "30" {
		t.Fatalf("unexpected last rate: %v", row)
	}
}

// Spec 0006 criteria 17 and 21 (NFR-004, NFR-006).
func TestBulkUpUsesBytesReceivedBySink(t *testing.T) {
	var received atomic.Uint64
	sink := listenFake(t, func(c net.Conn) {
		defer c.Close()
		if err := c.SetReadDeadline(time.Now().Add(time.Second)); err != nil {
			return
		}
		var buf [1024]byte
		for {
			n, err := c.Read(buf[:])
			received.Add(uint64(n))
			if err != nil {
				return
			}
			time.Sleep(15 * time.Millisecond)
		}
	})
	stats := listenFake(t, func(c net.Conn) {
		defer c.Close()
		// bytes_in includes non-sink traffic. The reported goodput must
		// come from sink_bytes_in, even though the client writes faster.
		fmt.Fprintf(c, "core_max_pct 0\nbytes_in 4000000000\nsink_bytes_in %d\n", received.Load())
	})
	echo := listenEcho(t, 64)
	dir := t.TempDir()
	var out, stderr bytes.Buffer
	code := run([]string{"run", "-mode", "bulk-up", "-direct", "-dest", sink.Addr().String(),
		"-probe", echo.Addr().String(), "-sessions", "1", "-open-rate", "200", "-warmup", "0s",
		"-sustain", "250ms", "-mock-stats", stats.Addr().String(), "-test", "smoke", "-out", dir},
		&out, &stderr, envPass)
	if code != 0 {
		t.Fatalf("exit %d: %s", code, &stderr)
	}
	row := lastSummary(t, dir)
	got, err := strconv.ParseUint(row["goodput_bps"], 10, 64)
	if err != nil || got < 1000 || got > 100000 || row["jain_index"] != "1" {
		t.Fatalf("unexpected receiving-end measurements: %v", row)
	}
}

// Spec 0006 criterion 18 (NFR-004).
func TestRRMeasuresScheduledEchoes(t *testing.T) {
	echo := listenEcho(t, 17)
	dir := t.TempDir()
	var out, stderr bytes.Buffer
	code := run([]string{"run", "-mode", "rr", "-direct", "-dest", echo.Addr().String(),
		"-sessions", "1,2", "-size", "17", "-rate-per-session", "20", "-open-rate", "200",
		"-sustain", "180ms", "-test", "smoke", "-out", dir}, &out, &stderr, envPass)
	if code != 0 {
		t.Fatalf("exit %d: %s", code, &stderr)
	}
	rows := readSummary(t, dir)
	if len(rows) != 3 {
		t.Fatalf("expected two points: %v", rows)
	}
	if row := lastSummary(t, dir); row["workload"] != "rr" || row["echo_us_p99"] == "0" ||
		row["sessions_established"] != "2" {
		t.Fatalf("unexpected measurements: %v", row)
	}
}

// Spec 0006 criteria 18 and 22 (NFR-004, NFR-025).
func TestRRContinuesSendingWhenEchoStalls(t *testing.T) {
	var opens atomic.Int32
	echo := listenFake(t, func(c net.Conn) {
		defer c.Close()
		var frame [64]byte
		for {
			if _, err := io.ReadFull(c, frame[:]); err != nil {
				return
			}
			if opens.Add(1) == 1 {
				if _, err := c.Write(frame[:]); err != nil {
					return
				}
			}
		}
	})
	dir := t.TempDir()
	var out, stderr bytes.Buffer
	code := run([]string{"run", "-mode", "rr", "-direct", "-dest", echo.Addr().String(),
		"-sessions", "1", "-size", "64", "-rate-per-session", "25", "-open-rate", "200",
		"-sustain", "250ms", "-test", "smoke", "-out", dir}, &out, &stderr, envPass)
	if code != 1 || opens.Load() < 3 {
		t.Fatalf("expected pipelined sends and a failed point, exit %d, %d requests, %s", code, opens.Load(), &stderr)
	}
	if row := lastSummary(t, dir); row["pass"] != "false" || row["closed_unexpected"] != "1" {
		t.Fatalf("unexpected row: %v", row)
	}
}
