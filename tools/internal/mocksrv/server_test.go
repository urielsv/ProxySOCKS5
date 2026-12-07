package mocksrv

import (
	"context"
	"errors"
	"io"
	"net"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

func start(t *testing.T, cfg Config) *Running {
	t.Helper()
	r, err := Start(cfg)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(r.Close)
	return r
}

func dial(t *testing.T, addr net.Addr) net.Conn {
	t.Helper()
	conn, err := net.Dial("tcp", addr.String())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = conn.Close() })
	return conn
}

func readFull(t *testing.T, conn net.Conn, n int) []byte {
	t.Helper()
	buf := make([]byte, n)
	if _, err := io.ReadFull(conn, buf); err != nil {
		t.Fatal(err)
	}
	return buf
}

func stats(t *testing.T, addr net.Addr) map[string]string {
	t.Helper()
	conn, err := net.Dial("tcp", addr.String())
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = conn.Close() }()
	_ = conn.SetDeadline(time.Now().Add(2 * time.Second))
	body, err := io.ReadAll(conn)
	if err != nil {
		t.Fatal(err)
	}
	out := make(map[string]string)
	for _, line := range strings.Split(strings.TrimSpace(string(body)), "\n") {
		name, value, ok := strings.Cut(line, " ")
		if !ok {
			t.Fatalf("stats line %q", line)
		}
		out[name] = value
	}
	for _, name := range []string{"conns_current", "conns_total", "bytes_in", "bytes_out", "core_max_pct"} {
		if _, ok := out[name]; !ok {
			t.Fatalf("missing %s in %q", name, body)
		}
	}
	return out
}

func TestEchoReturnsWhatItReads(t *testing.T) {
	r := start(t, Config{Echo: []string{"127.0.0.1:0"}, Stats: "127.0.0.1:0", Buf: 64})
	conn := dial(t, r.Echo[0])
	payload := make([]byte, 10000)
	for i := range payload {
		payload[i] = byte(i)
	}
	if _, err := conn.Write(payload); err != nil {
		t.Fatal(err)
	}
	got := readFull(t, conn, len(payload))
	for i := range payload {
		if got[i] != payload[i] {
			t.Fatalf("byte %d = %d, want %d", i, got[i], payload[i])
		}
	}
	_ = conn.Close()
	st := waitStats(t, r.Stats, func(m map[string]string) bool {
		return m["bytes_in"] == "10000" && m["bytes_out"] == "10000" && m["conns_current"] == "0"
	})
	if st["conns_total"] != "1" {
		t.Fatalf("conns_total = %s", st["conns_total"])
	}
}

func TestEchoStopsReadingWhenPeerDoesNot(t *testing.T) {
	r := start(t, Config{Echo: []string{"127.0.0.1:0"}, Buf: 32})
	conn := dial(t, r.Echo[0])
	// One buffer is written back and then the handler blocks in Write, so it
	// stops reading. A multi-megabyte write must not complete.
	_ = conn.SetWriteDeadline(time.Now().Add(300 * time.Millisecond))
	n, err := conn.Write(make([]byte, 8<<20))
	if err == nil {
		t.Fatalf("wrote all %d bytes while the server should have stopped reading", n)
	}
	if n >= 8<<20 {
		t.Fatalf("wrote %d bytes", n)
	}
}

func TestSinkDiscards(t *testing.T) {
	r := start(t, Config{Sink: []string{"127.0.0.1:0"}, Stats: "127.0.0.1:0"})
	conn := dial(t, r.Sink[0])
	if _, err := conn.Write([]byte("hello")); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(100 * time.Millisecond))
	_, err := conn.Read(make([]byte, 8))
	var ne net.Error
	if err == nil || !errors.As(err, &ne) || !ne.Timeout() {
		t.Fatalf("sink read = %v, want a timeout", err)
	}
	st := waitStats(t, r.Stats, func(m map[string]string) bool {
		return m["bytes_in"] == "5" && m["bytes_out"] == "0"
	})
	if st["bytes_out"] != "0" {
		t.Fatalf("bytes_out = %s", st["bytes_out"])
	}
}

func TestSourcePattern(t *testing.T) {
	r := start(t, Config{Source: []string{"127.0.0.1:0"}, Buf: 100})
	conn := dial(t, r.Source[0])
	got := readFull(t, conn, 1000)
	for i, b := range got {
		want := byte(uint64(i) % 251)
		if b != want {
			t.Fatalf("byte %d = %d, want %d", i, b, want)
		}
	}
}

func TestSlowRate(t *testing.T) {
	const (
		rate = 500000
		n    = 100000
	)
	r := start(t, Config{
		Slow: []string{"127.0.0.1:0"}, Buf: 4096, SlowRate: rate,
	})
	conn := dial(t, r.Slow[0])
	payload := make([]byte, n)
	for i := range payload {
		payload[i] = byte(i)
	}
	startAt := time.Now()
	if _, err := conn.Write(payload); err != nil {
		t.Fatal(err)
	}
	got := readFull(t, conn, n)
	elapsed := time.Since(startAt)
	for i := range payload {
		if got[i] != payload[i] {
			t.Fatalf("byte %d = %d, want %d", i, got[i], payload[i])
		}
	}
	want := time.Duration(n) * time.Second / rate
	lo := time.Duration(float64(want) * 0.9)
	// Pacing only ever adds delay, so a loaded -race runner may be slow but never fast.
	hi := want * 3
	if elapsed < lo || elapsed > hi {
		t.Fatalf("paced transfer took %s, want %s to %s", elapsed, lo, hi)
	}
}

func TestSlowDelayHoldsTheEcho(t *testing.T) {
	r := start(t, Config{
		Slow: []string{"127.0.0.1:0"}, Buf: 32,
		SlowDelay: 150 * time.Millisecond, SlowRate: 1 << 20,
	})
	conn := dial(t, r.Slow[0])
	if _, err := conn.Write([]byte("x")); err != nil {
		t.Fatal(err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(40 * time.Millisecond))
	if _, err := conn.Read(make([]byte, 1)); err == nil {
		t.Fatal("echo arrived during the delay")
	}
	_ = conn.SetReadDeadline(time.Now().Add(time.Second))
	got := readFull(t, conn, 1)
	if string(got) != "x" {
		t.Fatalf("echo %q", got)
	}
}

func TestSlowRateZeroNeverReads(t *testing.T) {
	r := start(t, Config{
		Slow: []string{"127.0.0.1:0"}, Stats: "127.0.0.1:0",
		SlowDelay: 10 * time.Millisecond, SlowRate: 0,
	})
	conn := dial(t, r.Slow[0])
	time.Sleep(30 * time.Millisecond)
	_ = conn.SetReadDeadline(time.Now().Add(50 * time.Millisecond))
	if _, err := conn.Read(make([]byte, 8)); err == nil {
		t.Fatal("slow rate 0 wrote bytes")
	}
	_ = conn.SetWriteDeadline(time.Now().Add(200 * time.Millisecond))
	n, err := conn.Write(make([]byte, 4<<20))
	if err == nil || n >= 4<<20 {
		t.Fatalf("slow rate 0 read the write (%d bytes, err %v)", n, err)
	}
	st := stats(t, r.Stats)
	if st["bytes_in"] != "0" {
		t.Fatalf("bytes_in = %s, want 0", st["bytes_in"])
	}
}

func TestResetIsConnReset(t *testing.T) {
	r := start(t, Config{Reset: []string{"127.0.0.1:0"}})
	conn, err := net.Dial("tcp", r.Reset[0].String())
	// On macOS the RST can land before connect returns, which is the same reset.
	if err == nil {
		defer conn.Close()
		_, err = conn.Read(make([]byte, 8))
	}
	if !errors.Is(err, syscall.ECONNRESET) {
		t.Fatalf("read err = %v, want ECONNRESET", err)
	}
}

func TestResetAfterBytes(t *testing.T) {
	r := start(t, Config{Reset: []string{"127.0.0.1:0"}, ResetAfterBytes: 4, Buf: 8})
	conn := dial(t, r.Reset[0])
	if _, err := conn.Write([]byte("01234567")); err != nil {
		t.Fatal(err)
	}
	_, err := conn.Read(make([]byte, 8))
	if !errors.Is(err, syscall.ECONNRESET) {
		t.Fatalf("read err = %v, want ECONNRESET", err)
	}
}

func TestStartRejectsABadAddress(t *testing.T) {
	_, err := Start(Config{Echo: []string{"127.0.0.1:99999"}})
	if err == nil {
		t.Fatal("expected an error")
	}
}

func TestTwoEchoListeners(t *testing.T) {
	r := start(t, Config{Echo: []string{"127.0.0.1:0", "127.0.0.1:0"}})
	if len(r.Echo) != 2 {
		t.Fatalf("listeners = %d", len(r.Echo))
	}
	if r.Echo[0].String() == r.Echo[1].String() {
		t.Fatal("both listeners bound the same address")
	}
	for _, addr := range r.Echo {
		conn := dial(t, addr)
		if _, err := conn.Write([]byte("ab")); err != nil {
			t.Fatal(err)
		}
		got := readFull(t, conn, 2)
		if string(got) != "ab" {
			t.Fatalf("echo %q", got)
		}
	}
}

func TestStatsCoreMaxParses(t *testing.T) {
	r := start(t, Config{Stats: "127.0.0.1:0"})
	st := stats(t, r.Stats)
	if _, err := strconv.ParseFloat(st["core_max_pct"], 64); err != nil {
		t.Fatal(err)
	}
	if st["conns_current"] != "0" || st["conns_total"] != "0" {
		t.Fatalf("idle stats = %v", st)
	}
}

func waitStats(t *testing.T, addr net.Addr, ok func(map[string]string) bool) map[string]string {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	var last map[string]string
	for time.Now().Before(deadline) {
		last = stats(t, addr)
		if ok(last) {
			return last
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("stats never matched: %v", last)
	return nil
}

func TestTrackAfterShutdownClosesTheConn(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	st := &serverState{ctx: ctx, conns: make(map[net.Conn]struct{})}
	a, b := net.Pipe()
	defer b.Close()
	if st.track(a) {
		t.Fatal("tracked a conn after shutdown")
	}
	if len(st.conns) != 0 || st.current.Load() != 0 {
		t.Fatalf("conns %d current %d", len(st.conns), st.current.Load())
	}
	if _, err := b.Read(make([]byte, 1)); err != io.EOF {
		t.Fatalf("peer read err %v, want EOF", err)
	}
}
