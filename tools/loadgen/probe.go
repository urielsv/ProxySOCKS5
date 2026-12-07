package main

import (
	"context"
	"flag"
	"fmt"
	"io"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/socks5c"
)

func probe(args []string, stdout, stderr io.Writer, getenv func(string) string) int {
	fs := flag.NewFlagSet("probe", flag.ContinueOnError)
	fs.SetOutput(stderr)
	proxy := fs.String("proxy", "", "SOCKS proxy address")
	dest := fs.String("dest", "", "destination HOST:PORT, sent as given")
	atyp := fs.Int("atyp", 0, "address type 1, 3 or 4; 0 infers it from dest")
	expectStr := fs.String("expect", "", "expected reply code, for example 0x00")
	timeout := fs.Duration("timeout", 15*time.Second, "handshake deadline")
	if err := fs.Parse(args); err != nil {
		return 3
	}
	if *proxy == "" || *dest == "" {
		fmt.Fprintln(stderr, "probe needs -proxy and -dest")
		return 3
	}
	if *atyp != 0 && *atyp != 1 && *atyp != 3 && *atyp != 4 {
		fmt.Fprintln(stderr, "-atyp must be 1, 3 or 4")
		return 3
	}
	expect, expectSet, err := parseExpect(*expectStr)
	if err != nil {
		fmt.Fprintln(stderr, "-expect must be a reply byte, for example 0x00")
		return 3
	}
	host, port, err := splitDest(*dest)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 3
	}
	kind := byte(*atyp)
	if kind == 0 {
		kind = inferATYP(host)
	}
	user := getenv("LOADGEN_USER")
	pass := getenv("LOADGEN_PASS")
	if user == "" || pass == "" {
		fmt.Fprintln(stderr, "LOADGEN_USER and LOADGEN_PASS are required")
		return 3
	}
	cfg := &socks5c.Config{Proxy: *proxy, User: user, Pass: pass, Timeout: *timeout}
	res := dialProbe(cfg, socks5c.Dest{ATYP: kind, Host: host, Port: port})
	fmt.Fprintln(stdout, formatResult(res))
	if matched(res, expectSet, expect) {
		return 0
	}
	return 1
}

func dialProbe(cfg *socks5c.Config, dst socks5c.Dest) socks5c.Result {
	c, res := socks5c.Dial(context.Background(), cfg, dst, time.Now())
	if c != nil {
		_ = c.Close()
	}
	return res
}

func formatResult(res socks5c.Result) string {
	reply := "-"
	if res.Outcome == socks5c.OK || res.Outcome == socks5c.FailReply {
		reply = fmt.Sprintf("0x%02x", res.Reply)
	}
	name := res.Outcome.String()
	if res.Outcome == socks5c.FailReply {
		name = fmt.Sprintf("fail_reply_%02x", res.Reply)
	}
	requestFrom := res.T.Auth
	if requestFrom.IsZero() {
		requestFrom = res.T.Method
	}
	return fmt.Sprintf("%s reply=%s tcp_connect=%s method=%s auth=%s request=%s handshake=%s",
		name, reply,
		phase(res.T.Scheduled, res.T.Connected),
		phase(res.T.Connected, res.T.Method),
		phase(res.T.Method, res.T.Auth),
		phase(requestFrom, res.T.Reply),
		phase(res.T.Scheduled, res.T.Reply))
}

func phase(from, to time.Time) string {
	if from.IsZero() || to.IsZero() {
		return "-"
	}
	d := to.Sub(from)
	if d < 0 {
		d = 0
	}
	return d.String()
}

func matched(res socks5c.Result, expectSet bool, expect byte) bool {
	if !expectSet {
		return res.Outcome == socks5c.OK
	}
	if res.Outcome != socks5c.OK && res.Outcome != socks5c.FailReply {
		return false
	}
	return res.Reply == expect
}

func parseExpect(s string) (byte, bool, error) {
	if s == "" {
		return 0, false, nil
	}
	v, err := strconv.ParseUint(strings.TrimPrefix(strings.ToLower(s), "0x"), 16, 8)
	if err != nil {
		return 0, false, err
	}
	return byte(v), true, nil
}

func splitDest(s string) (string, uint16, error) {
	host, portStr, err := net.SplitHostPort(s)
	if err != nil {
		return "", 0, fmt.Errorf("dest: %w", err)
	}
	port, err := strconv.ParseUint(portStr, 10, 16)
	if err != nil {
		return "", 0, fmt.Errorf("dest port: %w", err)
	}
	return host, uint16(port), nil
}

func inferATYP(host string) byte {
	ip, err := netip.ParseAddr(host)
	if err != nil {
		return 0x03
	}
	if ip.Is4() {
		return 0x01
	}
	return 0x04
}
