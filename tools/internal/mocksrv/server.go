// Package mocksrv is the TCP stand-in for destinations the load generator talks to.
// Each connection has one buffer and never reads the next chunk until the previous
// write has finished, so a stalled peer stops the server from reading (criterion 3).
package mocksrv

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hostinfo"
	"github.com/urielsv/ProxySOCKS5/tools/internal/payload"
)

const defaultBuf = 16384

// Config is the listen set and the per-mode knobs. A mode with no addresses is off.
// SourceRate 0 writes as fast as the peer reads. SlowRate 0 never reads.
// ResetAfter and ResetAfterBytes are both zero for an immediate RST; if both are
// set, whichever happens first wins.
type Config struct {
	Echo            []string
	Sink            []string
	Source          []string
	Slow            []string
	Reset           []string
	Stats           string
	Buf             int
	SlowDelay       time.Duration
	SlowRate        int
	ResetAfterBytes int
	ResetAfter      time.Duration
	SourceRate      int
}

// Running is a started mocks process. Addrs are the addresses actually bound.
type Running struct {
	Echo   []net.Addr
	Sink   []net.Addr
	Source []net.Addr
	Slow   []net.Addr
	Reset  []net.Addr
	Stats  net.Addr

	cancel context.CancelFunc
	done   <-chan struct{}
	state  *serverState
}

// Start raises RLIMIT_NOFILE, listens, and serves until Close.
func Start(cfg Config) (*Running, error) {
	if cfg.Buf == 0 {
		cfg.Buf = defaultBuf
	}
	if cfg.Buf < 1 {
		return nil, errors.New("buf must be positive")
	}
	if _, _, err := hostinfo.RaiseNofile(); err != nil {
		return nil, fmt.Errorf("raise RLIMIT_NOFILE: %w", err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	st := &serverState{
		cfg:   cfg,
		conns: make(map[net.Conn]struct{}),
		cpu:   hostinfo.NewCPUSampler(""),
		ctx:   ctx,
	}
	var lns []net.Listener
	closeLns := func() {
		for _, ln := range lns {
			_ = ln.Close()
		}
	}

	fail := func(err error) (*Running, error) {
		cancel()
		closeLns()
		st.wg.Wait()
		return nil, err
	}
	listen := func(addrs []string, mode string) ([]net.Addr, error) {
		bound := make([]net.Addr, 0, len(addrs))
		for _, addr := range addrs {
			ln, err := net.Listen("tcp", addr)
			if err != nil {
				_, ret := fail(fmt.Errorf("%s %s: %w", mode, addr, err))
				return nil, ret
			}
			lns = append(lns, ln)
			bound = append(bound, ln.Addr())
			st.wg.Add(1)
			go st.accept(ln, mode)
		}
		return bound, nil
	}

	echo, err := listen(cfg.Echo, "echo")
	if err != nil {
		return nil, err
	}
	sink, err := listen(cfg.Sink, "sink")
	if err != nil {
		return nil, err
	}
	source, err := listen(cfg.Source, "source")
	if err != nil {
		return nil, err
	}
	slow, err := listen(cfg.Slow, "slow")
	if err != nil {
		return nil, err
	}
	reset, err := listen(cfg.Reset, "reset")
	if err != nil {
		return nil, err
	}
	var stats net.Addr
	if cfg.Stats != "" {
		ln, err := net.Listen("tcp", cfg.Stats)
		if err != nil {
			return fail(fmt.Errorf("stats %s: %w", cfg.Stats, err))
		}
		lns = append(lns, ln)
		stats = ln.Addr()
		st.wg.Add(1)
		go st.accept(ln, "stats")
	}
	if len(lns) == 0 {
		cancel()
		return nil, errors.New("no listen address")
	}

	done := make(chan struct{})
	go func() {
		<-ctx.Done()
		closeLns()
		st.closeConns()
		st.wg.Wait()
		close(done)
	}()
	return &Running{
		Echo: echo, Sink: sink, Source: source, Slow: slow, Reset: reset, Stats: stats,
		cancel: cancel, done: done, state: st,
	}, nil
}

// Close stops listeners and open connections and waits for handlers to return.
func (r *Running) Close() {
	r.cancel()
	<-r.done
}

type serverState struct {
	cfg     Config
	ctx     context.Context
	wg      sync.WaitGroup
	mu      sync.Mutex
	conns   map[net.Conn]struct{}
	current atomic.Uint64
	total   atomic.Uint64
	in      atomic.Uint64
	sinkIn  atomic.Uint64
	out     atomic.Uint64
	cpu     *hostinfo.CPUSampler
}

func (s *serverState) accept(ln net.Listener, mode string) {
	defer s.wg.Done()
	for {
		conn, err := ln.Accept()
		if err != nil {
			if s.ctx.Err() != nil || errors.Is(err, net.ErrClosed) {
				return
			}
			// A transient accept error must not spin the core.
			if wait(s.ctx, 10*time.Millisecond) != nil {
				return
			}
			continue
		}
		if mode == "stats" {
			s.wg.Add(1)
			go s.stats(conn)
			continue
		}
		if !s.track(conn) {
			continue
		}
		s.wg.Add(1)
		go s.serve(conn, mode)
	}
}

// track reports false and closes conn once shutdown started, since closeConns may already have run.
func (s *serverState) track(conn net.Conn) bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.ctx.Err() != nil {
		_ = conn.Close()
		return false
	}
	s.conns[conn] = struct{}{}
	s.current.Add(1)
	s.total.Add(1)
	return true
}

func (s *serverState) serve(conn net.Conn, mode string) {
	defer s.wg.Done()
	defer s.untrack(conn)
	switch mode {
	case "echo":
		s.echo(conn)
	case "sink":
		s.sink(conn)
	case "source":
		s.source(conn)
	case "slow":
		s.slow(conn)
	case "reset":
		s.reset(conn)
	default:
		_ = conn.Close()
	}
}

func (s *serverState) untrack(conn net.Conn) {
	_ = conn.Close()
	s.mu.Lock()
	delete(s.conns, conn)
	s.mu.Unlock()
	s.current.Add(^uint64(0))
}

func (s *serverState) closeConns() {
	s.mu.Lock()
	defer s.mu.Unlock()
	for conn := range s.conns {
		_ = conn.Close()
	}
}

func (s *serverState) echo(conn net.Conn) {
	buf := make([]byte, s.cfg.Buf)
	for {
		n, err := conn.Read(buf)
		if n > 0 {
			s.in.Add(uint64(n))
			if werr := writeFull(conn, buf[:n]); werr != nil {
				return
			}
			s.out.Add(uint64(n))
		}
		if err != nil {
			return
		}
	}
}

func (s *serverState) sink(conn net.Conn) {
	buf := make([]byte, s.cfg.Buf)
	for {
		n, err := conn.Read(buf)
		if n > 0 {
			s.in.Add(uint64(n))
			s.sinkIn.Add(uint64(n))
		}
		if err != nil {
			return
		}
	}
}

func (s *serverState) source(conn net.Conn) {
	buf := make([]byte, s.cfg.Buf)
	var offset uint64
	start := time.Now()
	var sent int
	for {
		payload.Pattern(buf, offset)
		if err := writeFull(conn, buf); err != nil {
			return
		}
		s.out.Add(uint64(len(buf)))
		offset += uint64(len(buf))
		sent += len(buf)
		if s.cfg.SourceRate > 0 {
			if err := wait(s.ctx, pace(start, sent, s.cfg.SourceRate)); err != nil {
				return
			}
		}
	}
}

func (s *serverState) slow(conn net.Conn) {
	if err := wait(s.ctx, s.cfg.SlowDelay); err != nil {
		return
	}
	// Rate 0 never reads: the peer's window fills and stays full.
	if s.cfg.SlowRate == 0 {
		<-s.ctx.Done()
		return
	}
	buf := make([]byte, s.cfg.Buf)
	start := time.Now()
	var sent int
	for {
		n, err := conn.Read(buf)
		if n > 0 {
			s.in.Add(uint64(n))
			if werr := writeFull(conn, buf[:n]); werr != nil {
				return
			}
			s.out.Add(uint64(n))
			sent += n
			if werr := wait(s.ctx, pace(start, sent, s.cfg.SlowRate)); werr != nil {
				return
			}
		}
		if err != nil {
			return
		}
	}
}

func (s *serverState) reset(conn net.Conn) {
	switch {
	case s.cfg.ResetAfter > 0 && s.cfg.ResetAfterBytes > 0:
		// The read deadline is the timer, so bytes and time share one path.
		_ = conn.SetReadDeadline(time.Now().Add(s.cfg.ResetAfter))
		s.readN(conn, s.cfg.ResetAfterBytes)
	case s.cfg.ResetAfterBytes > 0:
		s.readN(conn, s.cfg.ResetAfterBytes)
	case s.cfg.ResetAfter > 0:
		if err := wait(s.ctx, s.cfg.ResetAfter); err != nil {
			return
		}
	}
	if tc, ok := conn.(*net.TCPConn); ok {
		_ = tc.SetLinger(0)
	}
	_ = conn.Close()
}

func (s *serverState) readN(conn net.Conn, n int) {
	buf := make([]byte, s.cfg.Buf)
	left := n
	for left > 0 {
		want := len(buf)
		if want > left {
			want = left
		}
		got, err := conn.Read(buf[:want])
		if got > 0 {
			s.in.Add(uint64(got))
			left -= got
		}
		if err != nil {
			return
		}
	}
}

func (s *serverState) stats(conn net.Conn) {
	defer s.wg.Done()
	defer func() { _ = conn.Close() }()
	var b strings.Builder
	fmt.Fprintf(&b, "conns_current %d\n", s.current.Load())
	fmt.Fprintf(&b, "conns_total %d\n", s.total.Load())
	fmt.Fprintf(&b, "bytes_in %d\n", s.in.Load())
	fmt.Fprintf(&b, "bytes_out %d\n", s.out.Load())
	fmt.Fprintf(&b, "sink_bytes_in %d\n", s.sinkIn.Load())
	fmt.Fprintf(&b, "core_max_pct %.2f\n", s.cpu.MaxBusyPct())
	_ = writeFull(conn, []byte(b.String()))
}

func writeFull(conn net.Conn, p []byte) error {
	for len(p) > 0 {
		n, err := conn.Write(p)
		if n > 0 {
			p = p[n:]
		}
		if err != nil {
			return err
		}
		if n == 0 {
			return io.ErrShortWrite
		}
	}
	return nil
}

// pace is how long to sleep so that sent bytes, starting at start, average rate bytes/s.
func pace(start time.Time, sent, rate int) time.Duration {
	if rate <= 0 || sent <= 0 {
		return 0
	}
	want := time.Duration(sent) * time.Second / time.Duration(rate)
	lag := want - time.Since(start)
	if lag < 0 {
		return 0
	}
	return lag
}

func wait(ctx context.Context, d time.Duration) error {
	if d <= 0 {
		return nil
	}
	t := time.NewTimer(d)
	defer t.Stop()
	select {
	case <-t.C:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}
