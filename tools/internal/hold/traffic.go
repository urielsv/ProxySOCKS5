package hold

import (
	"bytes"
	"context"
	"io"
	"math"
	"net"
	"slices"
	"strconv"
	"sync/atomic"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/payload"
	"github.com/urielsv/ProxySOCKS5/tools/internal/results"
	"github.com/urielsv/ProxySOCKS5/tools/internal/sched"
	"github.com/urielsv/ProxySOCKS5/tools/internal/socks5c"
)

func (cfg Config) bulk() bool {
	return cfg.Mode == "bulk-down" || cfg.Mode == "bulk-up"
}

func positiveRate(rate float64) bool {
	return rate > 0 && rate <= float64(time.Second)
}

func validateTraffic(cfg Config) string {
	if len(cfg.Levels) == 0 {
		return "run: workload needs a session grid or rate ladder"
	}
	if cfg.ExpectCap != nil {
		return "run: -expect-cap is only supported by hold"
	}
	last := 0
	for _, n := range cfg.Levels {
		if n <= last || n >= math.MaxInt32 {
			return "run: workload levels must be positive, increasing, and fit a 32-bit counter"
		}
		last = n
	}
	switch cfg.Mode {
	case "churn":
		if cfg.PerRate <= 0 || float64(last)*cfg.PerRate.Seconds() >= math.MaxInt32 {
			return "churn: -per-rate must be positive and the schedule must fit a 32-bit counter"
		}
		return ""
	case "rr":
		if cfg.Payload <= 0 || !positiveRate(cfg.RRRate) ||
			cfg.RRRate < float64(time.Second)/float64(math.MaxInt64) {
			return "rr: -size and -rate-per-session must be positive and schedulable"
		}
	case "bulk-down", "bulk-up":
		if cfg.Probe.Port == 0 || cfg.Warmup < 0 || cfg.Warmup > time.Duration(math.MaxInt64)-cfg.Sustain {
			return "bulk: -probe is required and -warmup must be nonnegative"
		}
		if cfg.Mode == "bulk-up" && len(cfg.MockStats) == 0 {
			return "bulk-up: -mock-stats is required to measure received bytes"
		}
	default:
		return "run: unknown workload"
	}
	if cfg.Sustain <= 0 || !positiveRate(cfg.OpenRate) ||
		float64(time.Second)*float64(last)/cfg.OpenRate >= float64(math.MaxInt64) {
		return "run: -sustain and -open-rate must be positive and schedulable"
	}
	return ""
}

func destAddress(dest socks5c.Dest) string {
	if dest.Port == 0 {
		return ""
	}
	return net.JoinHostPort(dest.Host, strconv.Itoa(int(dest.Port)))
}

type trafficPoint struct {
	transfer          context.Context
	stopTransfer      context.CancelFunc
	until             time.Time
	start, probeStart chan struct{}
	started, probed   time.Time
	bytes             []atomic.Uint64
	before            []uint64
	sinkBytes         uint64
	sinkOK            bool
	seconds           float64
	count             int
}

func newTrafficPoint(ctx context.Context, cfg Config, n int) *trafficPoint {
	t := &trafficPoint{start: make(chan struct{}), probeStart: make(chan struct{}), count: n}
	if cfg.bulk() {
		t.transfer, t.stopTransfer = context.WithCancel(ctx)
		t.bytes = make([]atomic.Uint64, n)
	}
	return t
}

func scheduledOpens(cfg Config, n int) (int, float64) {
	if cfg.Mode == "churn" {
		return int(math.Ceil(float64(n) * cfg.PerRate.Seconds())), float64(n)
	}
	if cfg.bulk() {
		return n + 1, cfg.OpenRate
	}
	return n, cfg.OpenRate
}

func (t *trafficPoint) measure(ctx context.Context, cfg Config, telemetry *pointTelemetry) {
	switch cfg.Mode {
	case "hold":
		holdFor(ctx, cfg)
	case "rr":
		t.started = time.Now()
		t.until = t.started.Add(cfg.Sustain)
		close(t.start)
		_, _ = sched.SleepUntil(ctx, t.until)
	case "bulk-up", "bulk-down":
		defer t.stopTransfer()
		close(t.start)
		if !waitWindow(ctx, cfg.Warmup) {
			return
		}
		var received uint64
		if cfg.Mode == "bulk-up" {
			received, t.sinkOK = telemetry.sampleMocks(ctx, &results.SeriesRow{})
		}
		t.before = t.snapshot()
		t.probed = time.Now()
		t.until = t.probed.Add(cfg.Sustain)
		close(t.probeStart)
		if _, ok := sched.SleepUntil(ctx, t.until); !ok || ctx.Err() != nil {
			return
		}
		t.seconds = time.Since(t.probed).Seconds()
		t.stopTransfer()
		if cfg.Mode == "bulk-up" {
			end, ok := telemetry.sampleMocks(ctx, &results.SeriesRow{})
			t.sinkOK = t.sinkOK && ok && end >= received
			if t.sinkOK {
				t.sinkBytes = end - received
			}
		}
	}
}

func waitWindow(ctx context.Context, duration time.Duration) bool {
	_, ok := sched.SleepUntil(ctx, time.Now().Add(duration))
	return ok && ctx.Err() == nil
}

func (t *trafficPoint) snapshot() []uint64 {
	out := make([]uint64, len(t.bytes))
	for i := range t.bytes {
		out[i] = t.bytes[i].Load()
	}
	return out
}

func (t *trafficPoint) session(ctx context.Context, cfg Config, st *pointStats, m *metrics, id int, conn net.Conn) {
	defer conn.Close()
	if cfg.Mode == "churn" {
		return
	}
	if cfg.bulk() {
		ctx = t.transfer
	}
	stop := context.AfterFunc(ctx, func() {
		if tcp, ok := conn.(*net.TCPConn); ok {
			_ = tcp.CloseWrite()
		}
		_ = conn.SetDeadline(time.Now())
	})
	defer stop()
	if cfg.bulk() && id == t.count {
		select {
		case <-ctx.Done():
		case <-t.probeStart:
			exchange(ctx, conn, st, m, uint32(id), 64, sched.Schedule{Start: t.probed, Interval: 100 * time.Millisecond}, t.until, cfg.EchoP99)
		}
		return
	}
	select {
	case <-ctx.Done():
		return
	case <-t.start:
	}
	if cfg.Mode == "rr" {
		interval := time.Duration(float64(time.Second) / cfg.RRRate)
		phase := time.Duration(float64(interval) * float64(id) / float64(t.count))
		exchange(ctx, conn, st, m, uint32(id), cfg.Payload, sched.Schedule{Start: t.started, Phase: phase, Interval: interval}, t.until, cfg.EchoP99)
		return
	}
	bulkTransfer(ctx, conn, st, &t.bytes[id], cfg.Mode == "bulk-down", cfg.Verify)
}

func exchange(ctx context.Context, conn net.Conn, st *pointStats, m *metrics, id uint32, size int,
	schedule sched.Schedule, end time.Time, echoLimit time.Duration) {
	sessionCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	var sent atomic.Int64
	writerDone := make(chan struct{})
	go func() {
		defer close(writerDone)
		block := make([]byte, min(size, 16*1024))
		for seq := int64(0); sessionCtx.Err() == nil; seq++ {
			when := schedule.At(seq)
			if !when.Before(end) {
				return
			}
			lag, ok := sched.SleepUntil(sessionCtx, when)
			if !ok || sessionCtx.Err() != nil || !time.Now().Before(end) {
				return
			}
			m.lag.Record(int64(lag))
			sent.Store(seq + 1)
			for offset := 0; offset < size; {
				chunk := block[:min(len(block), size-offset)]
				transactionChunk(chunk, size, offset, id, uint64(seq), when)
				if err := writeFull(conn, chunk); err != nil {
					_ = conn.SetReadDeadline(time.Now())
					return
				}
				offset += len(chunk)
				st.bytesUp.Add(uint64(len(chunk)))
			}
		}
	}()

	expected, echoed := make([]byte, min(size, 16*1024)), make([]byte, min(size, 16*1024))
	var completed int64
	defer func() {
		cancel()
		_ = conn.SetWriteDeadline(time.Now())
		<-writerDone
		if ctx.Err() != nil {
			cutoff := minTime(time.Now(), end)
			// Outstanding transactions at the cutoff have a lower bound on
			// latency. One already older than P6 is a stalled session.
			if cutoff.Sub(schedule.At(completed)) > echoLimit {
				st.closed.Add(1)
				m.latency.Record(cutoff.Sub(schedule.At(completed)).Nanoseconds())
			}
			if cutoff.Sub(schedule.At(sent.Load())) > 0 {
				m.lag.Record(cutoff.Sub(schedule.At(sent.Load())).Nanoseconds())
			}
		}
	}()
	for ctx.Err() == nil {
		when := schedule.At(completed)
		if !when.Before(end) {
			return
		}
		for offset := 0; offset < size; {
			n := min(len(echoed), size-offset)
			if _, err := io.ReadFull(conn, echoed[:n]); err != nil {
				if ctx.Err() == nil {
					st.closed.Add(1)
				}
				return
			}
			st.bytesDown.Add(uint64(n))
			transactionChunk(expected[:n], size, offset, id, uint64(completed), when)
			if !bytes.Equal(expected[:n], echoed[:n]) {
				st.mismatch.Add(1)
				return
			}
			offset += n
		}
		if now := time.Now(); !now.After(end) {
			m.latency.Record(now.Sub(when).Nanoseconds())
			completed++
		} else {
			return
		}
	}
}

func minTime(a, b time.Time) time.Time {
	if a.Before(b) {
		return a
	}
	return b
}

func transactionChunk(chunk []byte, size, offset int, id uint32, seq uint64, when time.Time) {
	switch {
	case size < payload.FrameMin:
		var frame [payload.FrameMin]byte
		payload.Encode(frame[:], id, seq, when)
		// Fold the frame into short transactions, retaining input from
		// the session, sequence and schedule even at small sizes.
		clear(chunk)
		for i, b := range frame[4:] {
			chunk[i%len(chunk)] ^= b
		}
	case offset == 0:
		payload.Encode(chunk, id, seq, when)
	default:
		payload.Pattern(chunk, seq+uint64(offset-payload.FrameMin))
	}
}

func bulkTransfer(ctx context.Context, conn net.Conn, st *pointStats, count *atomic.Uint64, download, verify bool) {
	buf := make([]byte, 16*1024)
	var offset uint64
	for ctx.Err() == nil {
		var n int
		var err error
		if download {
			n, err = conn.Read(buf)
			if verify {
				for i, b := range buf[:n] {
					if b != byte((offset+uint64(i))%251) {
						st.mismatch.Add(1)
						return
					}
				}
			}
			st.bytesDown.Add(uint64(n))
		} else {
			if verify {
				payload.Pattern(buf, offset)
			}
			n, err = conn.Write(buf)
			st.bytesUp.Add(uint64(n))
		}
		count.Add(uint64(n))
		offset += uint64(n)
		if err != nil || n == 0 {
			if ctx.Err() == nil {
				st.closed.Add(1)
			}
			return
		}
	}
}

func (t *trafficPoint) results(cfg Config, n int, row *results.SummaryRow) {
	if cfg.Mode == "churn" {
		row.OpenRate = n
		return
	}
	if !cfg.bulk() || t.seconds <= 0 {
		return
	}
	// Workers have stopped, so an interrupted write's partial count is visible.
	sizes := t.snapshot()
	var total, squares float64
	for i := range sizes {
		sizes[i] -= t.before[i]
		size := float64(sizes[i])
		total += size
		squares += size * size
	}
	slices.Sort(sizes)
	row.PerSessionMin = uint64(float64(sizes[0]) / t.seconds)
	row.PerSessionP10 = uint64(percentile(sizes, 0.1) / t.seconds)
	row.PerSessionP50 = uint64(percentile(sizes, 0.5) / t.seconds)
	row.PerSessionP90 = uint64(percentile(sizes, 0.9) / t.seconds)
	if squares > 0 {
		row.JainIndex = min(1, total*total/(float64(n)*squares))
	}
	if cfg.Mode == "bulk-up" {
		total = float64(t.sinkBytes)
	}
	row.Goodput = uint64(total / t.seconds)
}

func percentile(values []uint64, p float64) float64 {
	pos := p * float64(len(values)-1)
	i := int(pos)
	lo, hi := values[i], values[min(i+1, len(values)-1)]
	return float64(lo) + (pos-float64(i))*float64(hi-lo)
}
