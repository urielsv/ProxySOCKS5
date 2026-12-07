// Package socks5c is the load generator's SOCKS5 client (RFC 1928, RFC 1929).
// It timestamps each handshake phase and classifies a failed open into one outcome.
package socks5c

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/netip"
	"strconv"
	"time"
)

// Dest is the CONNECT target. Host is sent as given for the ATYP, not rewritten.
type Dest struct {
	ATYP byte
	Host string
	Port uint16
}

// Outcome is the single class of a finished open.
type Outcome int

const (
	OK Outcome = iota
	FailConnect
	RejectedByCap
	FailMethod
	FailAuth
	FailReply
	FailOther
)

func (o Outcome) String() string {
	switch o {
	case OK:
		return "ok"
	case FailConnect:
		return "fail_connect"
	case RejectedByCap:
		return "rejected_by_cap"
	case FailMethod:
		return "fail_method"
	case FailAuth:
		return "fail_auth"
	case FailReply:
		return "fail_reply"
	default:
		return "fail_other"
	}
}

// Timings are the absolute clocks of one open. Latencies are differences of these.
type Timings struct {
	Scheduled time.Time
	Connected time.Time
	Method    time.Time
	Auth      time.Time
	Reply     time.Time
}

// Result is one open. Bound is the BND address; it stays zero when BND.ADDR is a domain.
type Result struct {
	Outcome Outcome
	Reply   byte
	Bound   netip.AddrPort
	Err     error
	T       Timings
}

// Config is the dial. Proxy "" connects straight to Dest and skips the handshake.
// Pass is never included in String or any format verb.
type Config struct {
	Proxy     string
	User      string
	Pass      string
	Methods   []byte
	Timeout   time.Duration
	LocalAddr *net.TCPAddr
	ExpectCap bool
}

func (c Config) String() string { return c.redacted() }

// Format hides Pass for every verb, including the ones that ignore String.
func (c Config) Format(s fmt.State, verb rune) {
	_, _ = io.WriteString(s, c.redacted())
}

func (c Config) redacted() string {
	local := ""
	if c.LocalAddr != nil {
		local = c.LocalAddr.String()
	}
	return fmt.Sprintf("proxy=%s user=%s pass=<redacted> timeout=%s expect_cap=%t local=%s",
		c.Proxy, c.User, timeoutOf(&c), c.ExpectCap, local)
}

var (
	errMalformed = errors.New("socks5: malformed handshake")
	errCredLen   = errors.New("socks5: username and password must be 1 to 255 bytes")
	errDest      = errors.New("socks5: destination does not match ATYP")
)

// Dial connects and, unless Proxy is empty, runs the handshake.
// On any outcome other than OK the connection is closed and the returned Conn is nil.
func Dial(ctx context.Context, cfg *Config, dst Dest, scheduled time.Time) (net.Conn, Result) {
	if cfg == nil {
		cfg = &Config{}
	}
	if ctx == nil {
		ctx = context.Background()
	}
	r := Result{T: Timings{Scheduled: scheduled}}
	if cfg.Proxy != "" {
		if _, err := encodeRequest(dst); err != nil {
			r.Outcome = FailOther
			r.Err = err
			return nil, r
		}
	}
	dialCtx, cancel := context.WithTimeout(ctx, timeoutOf(cfg))
	c, err := (&net.Dialer{LocalAddr: cfg.LocalAddr}).DialContext(dialCtx, "tcp", dialAddr(cfg, dst))
	cancel()
	if err != nil {
		r.Outcome = FailConnect
		r.Err = err
		return nil, r
	}
	r.T.Connected = time.Now()
	if cfg.Proxy == "" {
		r.Outcome = OK
		return c, r
	}
	// A cancel after the dial has to unblock Handshake. The watcher may still
	// win the race after Handshake returns, so wait for it and clear its deadline.
	stop := make(chan struct{})
	done := make(chan struct{})
	go func() {
		defer close(done)
		select {
		case <-ctx.Done():
			_ = c.SetDeadline(time.Unix(0, 1))
		case <-stop:
		}
	}()
	Handshake(c, cfg, dst, &r)
	close(stop)
	<-done
	if r.Outcome != OK {
		_ = c.Close()
		return nil, r
	}
	_ = c.SetDeadline(time.Time{})
	return c, r
}

// Handshake runs the greeting, username/password and CONNECT on c.
// Bytes that follow a successful reply stay in c for the caller.
// The deadline is cleared before return so the workload is not cut short.
func Handshake(c net.Conn, cfg *Config, dst Dest, r *Result) {
	if r == nil {
		return
	}
	if cfg == nil {
		cfg = &Config{}
	}
	// A path that returns early must not look like success: OK is the zero value.
	r.Outcome = FailOther
	defer func() { _ = c.SetDeadline(time.Time{}) }()
	_ = c.SetDeadline(time.Now().Add(timeoutOf(cfg)))

	methods := methodsOf(cfg)
	if len(methods) == 0 || len(methods) > 255 {
		r.Err = errMalformed
		return
	}
	greet := make([]byte, 2+len(methods))
	greet[0] = 5
	greet[1] = byte(len(methods))
	copy(greet[2:], methods)
	if err := writeFull(c, greet); err != nil {
		// Nothing has been read yet, so a reset here is still zero selection bytes.
		if isTimeout(err) {
			r.Err = err
			return
		}
		if cfg.ExpectCap {
			r.Outcome = RejectedByCap
		} else {
			r.Outcome = FailConnect
		}
		r.Err = err
		return
	}

	var sel [2]byte
	n, err := io.ReadFull(c, sel[:])
	if isTimeout(err) {
		r.Err = err
		return
	}
	// Zero bytes is the cap rule. A short read is a dropped greeting.
	if n == 0 {
		if cfg.ExpectCap {
			r.Outcome = RejectedByCap
		} else {
			r.Outcome = FailConnect
		}
		r.Err = err
		return
	}
	if err != nil {
		failIO(r, err, FailConnect)
		return
	}
	r.T.Method = time.Now()
	if sel[0] != 5 || sel[1] == 0xff || !offered(methods, sel[1]) {
		r.Outcome = FailMethod
		r.Err = errMalformed
		return
	}
	if sel[1] == 0x02 {
		if err := writeAuth(c, cfg.User, cfg.Pass); err != nil {
			// A length error, a timeout or a dropped connection is not a status.
			r.Err = err
			return
		}
		var st [2]byte
		n, err := io.ReadFull(c, st[:])
		if isTimeout(err) {
			r.Err = err
			return
		}
		if err != nil && n == 0 {
			r.Outcome = FailOther
			r.Err = err
			return
		}
		if err != nil {
			r.Outcome = FailAuth
			r.Err = err
			return
		}
		r.T.Auth = time.Now()
		if st[0] != 1 || st[1] != 0 {
			r.Outcome = FailAuth
			r.Err = errMalformed
			return
		}
	}

	req, err := encodeRequest(dst)
	if err != nil {
		r.Err = err
		return
	}
	if err := writeFull(c, req); err != nil {
		failIO(r, err, FailOther)
		return
	}
	var hdr [4]byte
	if _, err := io.ReadFull(c, hdr[:]); err != nil {
		failIO(r, err, FailOther)
		return
	}
	r.Reply = hdr[1]
	if hdr[0] != 5 {
		r.T.Reply = time.Now()
		r.Err = errMalformed
		return
	}
	if hdr[1] != 0 {
		r.T.Reply = time.Now()
		r.Outcome = FailReply
		return
	}
	if hdr[2] != 0 {
		r.T.Reply = time.Now()
		r.Err = errMalformed
		return
	}
	bound, err := readBound(c, hdr[3])
	// The reply includes BND.ADDR, so the clock stops after that read.
	r.T.Reply = time.Now()
	if err != nil {
		failIO(r, err, FailOther)
		return
	}
	r.Bound = bound
	r.Outcome = OK
	r.Err = nil
}

func dialAddr(cfg *Config, dst Dest) string {
	if cfg.Proxy != "" {
		return cfg.Proxy
	}
	return net.JoinHostPort(dst.Host, strconv.Itoa(int(dst.Port)))
}

func timeoutOf(cfg *Config) time.Duration {
	if cfg == nil || cfg.Timeout <= 0 {
		return 15 * time.Second
	}
	return cfg.Timeout
}

func methodsOf(cfg *Config) []byte {
	if cfg == nil || len(cfg.Methods) == 0 {
		return []byte{0x02}
	}
	return cfg.Methods
}

func offered(methods []byte, m byte) bool {
	for _, x := range methods {
		if x == m {
			return true
		}
	}
	return false
}

func writeAuth(c net.Conn, user, pass string) error {
	if len(user) == 0 || len(user) > 255 || len(pass) == 0 || len(pass) > 255 {
		return errCredLen
	}
	buf := make([]byte, 3+len(user)+len(pass))
	buf[0] = 1
	buf[1] = byte(len(user))
	copy(buf[2:], user)
	buf[2+len(user)] = byte(len(pass))
	copy(buf[3+len(user):], pass)
	err := writeFull(c, buf)
	for i := range buf {
		buf[i] = 0
	}
	return err
}

func encodeRequest(dst Dest) ([]byte, error) {
	var addr []byte
	switch dst.ATYP {
	case 0x01:
		ip, err := netip.ParseAddr(dst.Host)
		if err != nil || !ip.Is4() {
			return nil, errDest
		}
		b := ip.As4()
		addr = b[:]
	case 0x04:
		ip, err := netip.ParseAddr(dst.Host)
		if err != nil || !ip.Is6() {
			return nil, errDest
		}
		b := ip.As16()
		addr = b[:]
	case 0x03:
		if dst.Host == "" || len(dst.Host) > 255 {
			return nil, errDest
		}
		addr = append([]byte{byte(len(dst.Host))}, dst.Host...)
	default:
		return nil, errDest
	}
	buf := make([]byte, 0, 6+len(addr))
	buf = append(buf, 5, 1, 0, dst.ATYP)
	buf = append(buf, addr...)
	buf = append(buf, byte(dst.Port>>8), byte(dst.Port))
	return buf, nil
}

// readBound consumes BND.ADDR and BND.PORT. A domain is discarded: the result
// bound stays the zero AddrPort, which is what the design records for ATYP 0x03.
func readBound(c net.Conn, atyp byte) (netip.AddrPort, error) {
	var raw []byte
	switch atyp {
	case 0x01:
		raw = make([]byte, 4)
	case 0x04:
		raw = make([]byte, 16)
	case 0x03:
		var n [1]byte
		if _, err := io.ReadFull(c, n[:]); err != nil {
			return netip.AddrPort{}, err
		}
		if _, err := io.ReadFull(c, make([]byte, n[0])); err != nil {
			return netip.AddrPort{}, err
		}
		var port [2]byte
		if _, err := io.ReadFull(c, port[:]); err != nil {
			return netip.AddrPort{}, err
		}
		return netip.AddrPort{}, nil
	default:
		return netip.AddrPort{}, errMalformed
	}
	if _, err := io.ReadFull(c, raw); err != nil {
		return netip.AddrPort{}, err
	}
	var port [2]byte
	if _, err := io.ReadFull(c, port[:]); err != nil {
		return netip.AddrPort{}, err
	}
	ip, ok := netip.AddrFromSlice(raw)
	if !ok {
		return netip.AddrPort{}, errMalformed
	}
	return netip.AddrPortFrom(ip, binary.BigEndian.Uint16(port[:])), nil
}

func failIO(r *Result, err error, during Outcome) {
	if isTimeout(err) {
		r.Outcome = FailOther
	} else {
		r.Outcome = during
	}
	r.Err = err
}

func isTimeout(err error) bool {
	var ne net.Error
	return errors.As(err, &ne) && ne.Timeout()
}

func writeFull(c net.Conn, p []byte) error {
	for len(p) > 0 {
		n, err := c.Write(p)
		if n > 0 {
			p = p[n:]
		}
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrNoProgress
		}
	}
	return nil
}
