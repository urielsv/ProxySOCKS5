package main

import (
	"bytes"
	"io"
	"net"
	"strings"
	"testing"
	"time"
)

func TestProbeUsage(t *testing.T) {
	var stdout, stderr bytes.Buffer
	if code := run(nil, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("code %d", code)
	}
	if code := run([]string{"probe"}, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("probe without dest: %d", code)
	}
	if code := run([]string{"nope"}, &stdout, &stderr, envPass); code != 3 {
		t.Fatalf("unknown: %d", code)
	}
}

func TestProbeRejectsPasswordOnTheCommandLine(t *testing.T) {
	var stdout, stderr bytes.Buffer
	code := run([]string{"probe", "-proxy", "127.0.0.1:1", "-dest", "1.2.3.4:80", "-pass", "s3cret-value"},
		&stdout, &stderr, envPass)
	if code != 3 {
		t.Fatalf("code %d", code)
	}
	if strings.Contains(stdout.String()+stderr.String(), "s3cret-value") {
		t.Fatalf("password on the command line was echoed:\n%s%s", stdout.String(), stderr.String())
	}
}

func TestProbeRequiresEnvCredentials(t *testing.T) {
	var stdout, stderr bytes.Buffer
	code := run([]string{"probe", "-proxy", "127.0.0.1:1", "-dest", "1.2.3.4:80"},
		&stdout, &stderr, func(string) string { return "" })
	if code != 3 {
		t.Fatalf("code %d stderr %s", code, stderr.String())
	}
}

func TestProbeSuccessHidesThePassword(t *testing.T) {
	ln := listenFake(t, func(c net.Conn) {
		defer c.Close()
		if _, err := readClient(c, "alice", "s3cret-value"); err != nil {
			return
		}
		_, _ = c.Write([]byte{5, 0, 0, 1, 1, 2, 3, 4, 0, 80})
	})
	var stdout, stderr bytes.Buffer
	code := run([]string{"probe", "-proxy", ln.Addr().String(), "-dest", "1.2.3.4:80", "-timeout", "2s"},
		&stdout, &stderr, envPass)
	if code != 0 {
		t.Fatalf("code %d stderr %s stdout %s", code, stderr.String(), stdout.String())
	}
	line := stdout.String()
	if strings.Contains(line, "s3cret-value") || strings.Contains(stderr.String(), "s3cret-value") {
		t.Fatalf("password leaked:\n%s%s", line, stderr.String())
	}
	if !strings.HasPrefix(line, "ok reply=0x00 ") {
		t.Fatalf("line %q", line)
	}
	for _, field := range []string{"tcp_connect=", "method=", "auth=", "request=", "handshake="} {
		if !strings.Contains(line, field) {
			t.Fatalf("line %q missing %s", line, field)
		}
	}
}

func TestProbeExpect(t *testing.T) {
	ln := listenFake(t, func(c net.Conn) {
		defer c.Close()
		if _, err := readClient(c, "alice", "s3cret-value"); err != nil {
			return
		}
		_, _ = c.Write([]byte{5, 0x05, 0, 1, 0, 0, 0, 0, 0, 0})
	})
	args := []string{"probe", "-proxy", ln.Addr().String(), "-dest", "Example.COM:443", "-atyp", "3", "-timeout", "2s"}
	var stdout, stderr bytes.Buffer
	if code := run(append(args, "-expect", "0x05"), &stdout, &stderr, envPass); code != 0 {
		t.Fatalf("expect match: code %d line %s", code, stdout.String())
	}
	if !strings.Contains(stdout.String(), "fail_reply_05 reply=0x05") {
		t.Fatalf("line %q", stdout.String())
	}
	stdout.Reset()
	if code := run(append(args, "-expect", "0x00"), &stdout, &stderr, envPass); code != 1 {
		t.Fatalf("expect mismatch: code %d", code)
	}
}

func TestInferATYP(t *testing.T) {
	if inferATYP("1.2.3.4") != 1 || inferATYP("2001:db8::1") != 4 || inferATYP("Example.COM") != 3 {
		t.Fatalf("infer %d %d %d", inferATYP("1.2.3.4"), inferATYP("2001:db8::1"), inferATYP("Example.COM"))
	}
}

func envPass(key string) string {
	switch key {
	case "LOADGEN_USER":
		return "alice"
	case "LOADGEN_PASS":
		return "s3cret-value"
	default:
		return ""
	}
}

func listenFake(t *testing.T, fn func(net.Conn)) net.Listener {
	t.Helper()
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = ln.Close() })
	go func() {
		for {
			c, err := ln.Accept()
			if err != nil {
				return
			}
			go fn(c)
		}
	}()
	return ln
}

func readClient(c net.Conn, user, pass string) ([]byte, error) {
	_ = c.SetDeadline(time.Now().Add(2 * time.Second))
	buf := make([]byte, 3)
	if _, err := io.ReadFull(c, buf); err != nil {
		return nil, err
	}
	if _, err := c.Write([]byte{5, 2}); err != nil {
		return nil, err
	}
	var hdr [2]byte
	if _, err := io.ReadFull(c, hdr[:]); err != nil {
		return nil, err
	}
	u := make([]byte, hdr[1])
	if _, err := io.ReadFull(c, u); err != nil {
		return nil, err
	}
	var pl [1]byte
	if _, err := io.ReadFull(c, pl[:]); err != nil {
		return nil, err
	}
	p := make([]byte, pl[0])
	if _, err := io.ReadFull(c, p); err != nil {
		return nil, err
	}
	if string(u) != user || string(p) != pass {
		return nil, io.ErrUnexpectedEOF
	}
	if _, err := c.Write([]byte{1, 0}); err != nil {
		return nil, err
	}
	hdr4 := make([]byte, 4)
	if _, err := io.ReadFull(c, hdr4); err != nil {
		return nil, err
	}
	rest := 6
	if hdr4[3] == 3 {
		var n [1]byte
		if _, err := io.ReadFull(c, n[:]); err != nil {
			return nil, err
		}
		rest = int(n[0]) + 2
	}
	tail := make([]byte, rest)
	_, err := io.ReadFull(c, tail)
	return append(hdr4, tail...), err
}
