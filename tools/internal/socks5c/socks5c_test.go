package socks5c

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"net"
	"net/netip"
	"strconv"
	"testing"
	"time"
)

func TestHandshakeSucceedsForEachBoundATYP(t *testing.T) {
	user, pass := "alice", "s3cret"
	cases := []struct {
		name  string
		dst   Dest
		reply []byte
		bound netip.AddrPort
		want  []byte
	}{
		{
			name:  "ipv4",
			dst:   Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 80},
			reply: []byte{5, 0, 0, 1, 203, 0, 113, 5, 0x01, 0xbb},
			bound: netip.AddrPortFrom(netip.MustParseAddr("203.0.113.5"), 443),
			want:  []byte{5, 1, 0, 1, 1, 2, 3, 4, 0, 80},
		},
		{
			name:  "domain",
			dst:   Dest{ATYP: 0x03, Host: "Example.COM", Port: 443},
			reply: []byte{5, 0, 0, 3, 3, 'b', 'n', 'd', 0, 80},
			want:  append([]byte{5, 1, 0, 3, 11}, append([]byte("Example.COM"), 0x01, 0xbb)...),
		},
		{
			name:  "ipv6",
			dst:   Dest{ATYP: 0x04, Host: "2001:db8::1", Port: 53},
			reply: ipv6Reply("2001:db8::2", 443),
			bound: netip.AddrPortFrom(netip.MustParseAddr("2001:db8::2"), 443),
			want:  ipv6Request("2001:db8::1", 53),
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			gotReq := make(chan []byte, 1)
			cli := pipeServer(t, func(srv net.Conn) {
				req, _ := readClient(srv, user, pass)
				gotReq <- req
				_, _ = srv.Write(tc.reply)
			})
			res := handshake(t, cli, user, pass, tc.dst)
			if res.Outcome != OK || res.Reply != 0 {
				t.Fatalf("outcome %s reply %d err %v", res.Outcome, res.Reply, res.Err)
			}
			if res.Bound != tc.bound {
				t.Fatalf("bound %s, want %s", res.Bound, tc.bound)
			}
			if req := <-gotReq; !bytes.Equal(req, tc.want) {
				t.Fatalf("request %x, want %x", req, tc.want)
			}
			if res.T.Method.IsZero() || res.T.Auth.IsZero() || res.T.Reply.IsZero() {
				t.Fatal("phase timestamp missing")
			}
		})
	}
}

func TestHandshakeReadsReplyOneByteAtATime(t *testing.T) {
	reply := []byte{5, 0, 0, 1, 1, 2, 3, 4, 0, 80}
	cli := pipeServer(t, func(srv net.Conn) {
		_, _ = readClient(srv, "u", "p")
		for i := range reply {
			_, _ = srv.Write(reply[i : i+1])
		}
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "9.9.9.9", Port: 9})
	if res.Outcome != OK {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
}

func TestHandshakeLeavesBytesAfterTheReply(t *testing.T) {
	reply := []byte{5, 0, 0, 1, 1, 2, 3, 4, 0, 80}
	extra := []byte("early-echo")
	cli := pipeServer(t, func(srv net.Conn) {
		_, _ = readClient(srv, "u", "p")
		_, _ = srv.Write(append(append([]byte{}, reply...), extra...))
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "9.9.9.9", Port: 9})
	if res.Outcome != OK {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
	buf := make([]byte, len(extra))
	if _, err := io.ReadFull(cli, buf); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(buf, extra) {
		t.Fatalf("after reply %q", buf)
	}
}

func TestHandshakeMethodRejected(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		buf := make([]byte, 3)
		_, _ = io.ReadFull(srv, buf)
		_, _ = srv.Write([]byte{5, 0xff})
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
	if res.Outcome != FailMethod {
		t.Fatalf("outcome %s", res.Outcome)
	}
}

func TestHandshakeAuthRejected(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		buf := make([]byte, 3)
		_, _ = io.ReadFull(srv, buf)
		_, _ = srv.Write([]byte{5, 2})
		_, _, _ = readAuth(srv)
		_, _ = srv.Write([]byte{1, 0x01})
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
	if res.Outcome != FailAuth {
		t.Fatalf("outcome %s", res.Outcome)
	}
}

func TestHandshakeEveryFailingReplyCode(t *testing.T) {
	for code := byte(0x01); code <= 0x08; code++ {
		t.Run(fmt.Sprintf("%02x", code), func(t *testing.T) {
			reply := []byte{5, code, 0, 1, 0, 0, 0, 0, 0, 0}
			cli := pipeServer(t, func(srv net.Conn) {
				_, _ = readClient(srv, "u", "p")
				_, _ = srv.Write(reply)
			})
			res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
			if res.Outcome != FailReply || res.Reply != code {
				t.Fatalf("outcome %s reply %d", res.Outcome, res.Reply)
			}
		})
	}
}

func TestHandshakeZeroBytes(t *testing.T) {
	for _, expect := range []bool{false, true} {
		t.Run(fmt.Sprintf("expectCap=%t", expect), func(t *testing.T) {
			cli := pipeServer(t, func(srv net.Conn) {
				buf := make([]byte, 3)
				_, _ = io.ReadFull(srv, buf)
				_ = srv.Close()
			})
			cfg := &Config{User: "u", Pass: "p", Timeout: time.Second, ExpectCap: expect}
			var res Result
			Handshake(cli, cfg, Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1}, &res)
			want := FailConnect
			if expect {
				want = RejectedByCap
			}
			if res.Outcome != want {
				t.Fatalf("outcome %s, want %s", res.Outcome, want)
			}
		})
	}
}

func TestHandshakeResetBeforeAnySelection(t *testing.T) {
	for _, expect := range []bool{false, true} {
		t.Run(fmt.Sprintf("expectCap=%t", expect), func(t *testing.T) {
			cli, srv := net.Pipe()
			t.Cleanup(func() { _ = cli.Close(); _ = srv.Close() })
			_ = srv.Close()
			var res Result
			Handshake(cli, &Config{User: "u", Pass: "p", Timeout: time.Second, ExpectCap: expect},
				Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1}, &res)
			want := FailConnect
			if expect {
				want = RejectedByCap
			}
			if res.Outcome != want {
				t.Fatalf("outcome %s, want %s", res.Outcome, want)
			}
		})
	}
}

func TestHandshakeAuthLossIsNotFailAuth(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		buf := make([]byte, 3)
		_, _ = io.ReadFull(srv, buf)
		_, _ = srv.Write([]byte{5, 2})
		_, _, _ = readAuth(srv)
		_ = srv.Close()
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
	if res.Outcome != FailOther {
		t.Fatalf("outcome %s, want fail_other", res.Outcome)
	}
}

func TestReplyTimestampIncludesTheBoundAddress(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		_, _ = readClient(srv, "u", "p")
		_, _ = srv.Write([]byte{5, 0, 0, 1})
		time.Sleep(80 * time.Millisecond)
		_, _ = srv.Write([]byte{1, 2, 3, 4, 0, 80})
	})
	res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "9.9.9.9", Port: 9})
	if res.Outcome != OK {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
	if res.T.Reply.Sub(res.T.Method) < 50*time.Millisecond {
		t.Fatalf("reply stamped before BND.ADDR: %s", res.T.Reply.Sub(res.T.Method))
	}
}

func TestHandshakePartialSelectionIsFailConnect(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		buf := make([]byte, 3)
		_, _ = io.ReadFull(srv, buf)
		_, _ = srv.Write([]byte{5})
		_ = srv.Close()
	})
	var res Result
	Handshake(cli, &Config{User: "u", Pass: "p", Timeout: time.Second, ExpectCap: true},
		Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1}, &res)
	if res.Outcome != FailConnect {
		t.Fatalf("outcome %s, want fail_connect", res.Outcome)
	}
}

func TestHandshakeResetMidReply(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		srv, err := ln.Accept()
		if err != nil {
			return
		}
		defer srv.Close()
		_, _ = readClient(srv, "u", "p")
		_, _ = srv.Write([]byte{5, 0})
		if tc, ok := srv.(*net.TCPConn); ok {
			_ = tc.SetLinger(0)
		}
		_ = srv.Close()
	}()
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_, res := Dial(ctx, &Config{Proxy: ln.Addr().String(), User: "u", Pass: "p", Timeout: time.Second},
		Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 80}, time.Now())
	if res.Outcome != FailOther {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
}

func TestHandshakeMalformedVersion(t *testing.T) {
	t.Run("method", func(t *testing.T) {
		cli := pipeServer(t, func(srv net.Conn) {
			buf := make([]byte, 3)
			_, _ = io.ReadFull(srv, buf)
			_, _ = srv.Write([]byte{4, 2})
		})
		res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
		if res.Outcome != FailMethod {
			t.Fatalf("outcome %s", res.Outcome)
		}
	})
	t.Run("reply", func(t *testing.T) {
		cli := pipeServer(t, func(srv net.Conn) {
			_, _ = readClient(srv, "u", "p")
			_, _ = srv.Write([]byte{4, 0, 0, 1, 0, 0, 0, 0, 0, 0})
		})
		res := handshake(t, cli, "u", "p", Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1})
		if res.Outcome != FailOther {
			t.Fatalf("outcome %s", res.Outcome)
		}
	})
}

func TestHandshakeDeadline(t *testing.T) {
	cli := pipeServer(t, func(srv net.Conn) {
		buf := make([]byte, 3)
		_, _ = io.ReadFull(srv, buf)
		time.Sleep(time.Second)
	})
	cfg := &Config{User: "u", Pass: "p", Timeout: 30 * time.Millisecond}
	start := time.Now()
	var res Result
	Handshake(cli, cfg, Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 1}, &res)
	if res.Outcome != FailOther {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
	if time.Since(start) > time.Second {
		t.Fatal("deadline did not fire")
	}
}

func TestDialDirectSkipsTheHandshake(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	got := make(chan []byte, 1)
	go func() {
		srv, err := ln.Accept()
		if err != nil {
			got <- nil
			return
		}
		defer srv.Close()
		buf := make([]byte, 4)
		_, _ = io.ReadFull(srv, buf)
		got <- buf
	}()
	_, portStr, _ := net.SplitHostPort(ln.Addr().String())
	port, _ := strconv.Atoi(portStr)
	c, res := Dial(context.Background(), &Config{}, Dest{ATYP: 0x01, Host: "127.0.0.1", Port: uint16(port)}, time.Now())
	if res.Outcome != OK || c == nil {
		t.Fatalf("outcome %s err %v", res.Outcome, res.Err)
	}
	defer c.Close()
	if _, err := c.Write([]byte("ping")); err != nil {
		t.Fatal(err)
	}
	if buf := <-got; !bytes.Equal(buf, []byte("ping")) {
		t.Fatalf("destination read %q", buf)
	}
}

func TestDialRefusedIsFailConnect(t *testing.T) {
	ln, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	addr := ln.Addr().String()
	_ = ln.Close()
	c, res := Dial(context.Background(), &Config{Proxy: addr, User: "u", Pass: "p", Timeout: time.Second},
		Dest{ATYP: 0x01, Host: "1.2.3.4", Port: 80}, time.Now())
	if c != nil || res.Outcome != FailConnect {
		t.Fatalf("conn %v outcome %s", c, res.Outcome)
	}
}

func TestConfigStringHidesThePassword(t *testing.T) {
	cfg := Config{Proxy: "127.0.0.1:1080", User: "alice", Pass: "s3cret-value"}
	for _, s := range []string{cfg.String(), fmt.Sprint(cfg), fmt.Sprintf("%v", cfg), fmt.Sprintf("%+v", cfg), fmt.Sprintf("%#v", cfg)} {
		if bytes.Contains([]byte(s), []byte("s3cret-value")) {
			t.Fatalf("password leaked in %q", s)
		}
	}
}

func pipeServer(t *testing.T, fn func(net.Conn)) net.Conn {
	t.Helper()
	cli, srv := net.Pipe()
	t.Cleanup(func() { _ = cli.Close(); _ = srv.Close() })
	go fn(srv)
	return cli
}

func handshake(t *testing.T, c net.Conn, user, pass string, dst Dest) Result {
	t.Helper()
	var res Result
	res.T.Scheduled = time.Now()
	Handshake(c, &Config{User: user, Pass: pass, Timeout: 2 * time.Second}, dst, &res)
	return res
}

func readClient(c net.Conn, user, pass string) ([]byte, error) {
	buf := make([]byte, 3)
	if _, err := io.ReadFull(c, buf); err != nil {
		return nil, err
	}
	if !bytes.Equal(buf, []byte{5, 1, 2}) {
		return nil, io.ErrUnexpectedEOF
	}
	if _, err := c.Write([]byte{5, 2}); err != nil {
		return nil, err
	}
	u, p, err := readAuth(c)
	if err != nil {
		return nil, err
	}
	if u != user || p != pass {
		return nil, io.ErrUnexpectedEOF
	}
	if _, err := c.Write([]byte{1, 0}); err != nil {
		return nil, err
	}
	return readRequest(c)
}

func ipv6Request(host string, port uint16) []byte {
	addr := netip.MustParseAddr(host).As16()
	return append(append([]byte{5, 1, 0, 4}, addr[:]...), byte(port>>8), byte(port))
}

func ipv6Reply(host string, port uint16) []byte {
	addr := netip.MustParseAddr(host).As16()
	return append(append([]byte{5, 0, 0, 4}, addr[:]...), byte(port>>8), byte(port))
}

func readAuth(c net.Conn) (string, string, error) {
	var hdr [2]byte
	if _, err := io.ReadFull(c, hdr[:]); err != nil {
		return "", "", err
	}
	user := make([]byte, hdr[1])
	if _, err := io.ReadFull(c, user); err != nil {
		return "", "", err
	}
	var pl [1]byte
	if _, err := io.ReadFull(c, pl[:]); err != nil {
		return "", "", err
	}
	pass := make([]byte, pl[0])
	if _, err := io.ReadFull(c, pass); err != nil {
		return "", "", err
	}
	return string(user), string(pass), nil
}

func readRequest(c net.Conn) ([]byte, error) {
	hdr := make([]byte, 4)
	if _, err := io.ReadFull(c, hdr); err != nil {
		return nil, err
	}
	rest := 0
	switch hdr[3] {
	case 1:
		rest = 6
	case 4:
		rest = 18
	case 3:
		var n [1]byte
		if _, err := io.ReadFull(c, n[:]); err != nil {
			return nil, err
		}
		hdr = append(hdr, n[0])
		rest = int(n[0]) + 2
	default:
		return hdr, io.ErrUnexpectedEOF
	}
	tail := make([]byte, rest)
	if _, err := io.ReadFull(c, tail); err != nil {
		return nil, err
	}
	return append(hdr, tail...), nil
}
