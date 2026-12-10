// Package hold is the open-model session ramp: open i at start + i/rate,
// keep each session echoing until the step ends, then finish with a FIN.
package hold

import (
	"context"
	"errors"
	"fmt"
	"io"
	"math"
	"math/rand"
	"net"
	"os"
	"os/exec"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hdr"
	"github.com/urielsv/ProxySOCKS5/tools/internal/hostinfo"
	"github.com/urielsv/ProxySOCKS5/tools/internal/payload"
	"github.com/urielsv/ProxySOCKS5/tools/internal/results"
	"github.com/urielsv/ProxySOCKS5/tools/internal/sched"
	"github.com/urielsv/ProxySOCKS5/tools/internal/socks5c"
)

// Config is one hold run. ExpectCap nil means every session must succeed.
// Duration 0 runs the step ramp; a positive duration is a single level;
// a negative duration holds that level until ctx ends.
type Config struct {
	Mode                     string
	Levels                   []int
	Warmup, Sustain, PerRate time.Duration
	RRRate                   float64
	Probe                    socks5c.Dest
	Verify                   bool
	Proxy                    string
	ProxyPID                 int
	MockStats                []string
	Dests                    []socks5c.Dest
	Srcs                     []*net.TCPAddr
	User                     string
	Pass                     string
	Target                   int
	Step                     int
	OpenRate                 float64
	StepHold                 time.Duration
	Duration                 time.Duration
	Continue                 bool
	ExpectCap                *int
	Payload                  int
	Interval                 time.Duration
	Reps                     int
	Rest                     time.Duration
	Seed                     int64
	Test                     string
	Variant                  string
	Out                      string
	Commit                   string
	LevelRest                time.Duration // pause between points of modes that close their sessions
	Reference                string
	HandshakeP99             time.Duration
	EchoP99                  time.Duration
	LagP99                   time.Duration
	CoreMax                  float64
	RefRatio                 float64
	DialTimeout              time.Duration
}

// Run writes the run directory and returns the process exit code.
func Run(ctx context.Context, cfg Config) (code int, msg string) {
	if cfg.Mode == "" {
		cfg.Mode = "hold"
	}
	if msg := validate(cfg); msg != "" {
		return 3, msg
	}
	target := cfg.Target
	if cfg.Mode != "hold" {
		target = cfg.Levels[len(cfg.Levels)-1]
		if cfg.bulk() {
			target++
		}
		if cfg.Mode == "churn" {
			target = int(math.Ceil(float64(target) * min(cfg.PerRate, dialTimeout(cfg)).Seconds()))
		}
	}
	if code, msg := checkBudget(target, len(cfg.Srcs), len(cfg.Dests), cfg.Proxy != ""); code != 0 {
		return code, msg
	}
	if cfg.Commit == "" {
		cfg.Commit = shortCommit()
	}
	if cfg.Test == "" {
		cfg.Test = cfg.Mode
	}
	if cfg.CoreMax == 0 {
		cfg.CoreMax = 80
	}
	if cfg.RefRatio == 0 {
		cfg.RefRatio = 1.5
	}
	id := results.RunID(time.Now(), cfg.Test, cfg.Commit)
	w, err := results.Open(cfg.Out)
	if err != nil {
		return 3, err.Error()
	}
	defer func() {
		// A passed run whose files did not flush is not a pass.
		if cerr := w.Close(); cerr != nil && code == 0 {
			code = 3
			msg = cerr.Error()
		}
	}()
	if err := w.Params(toParams(cfg)); err != nil {
		return 3, err.Error()
	}
	if err := w.StubREADME(id); err != nil {
		return 3, err.Error()
	}
	ref, refChecked, err := loadRef(cfg.Reference)
	if err != nil {
		return 3, err.Error()
	}
	var failed, invalid, interrupted bool
	passes := make(map[int]int)
	twBaseline, _ := hostinfo.TimeWait("", 0)
	rest := func(minimum time.Duration) {
		restUntilDrained(ctx, minimum, twBaseline, func() (int, bool) { return hostinfo.TimeWait("", 0) }, sleepFor)
	}
	for rep := 1; rep <= cfg.Reps; rep++ {
		if ctx.Err() != nil {
			interrupted = true
			break
		}
		levels := levelList(cfg)
		var seq []int
		seq = append(seq, levels...)
		var n int
		for len(seq) > 0 {
			if ctx.Err() != nil {
				interrupted = true
				break
			}
			n, seq = seq[0], seq[1:]
			row, err := runPoint(ctx, cfg, w, id, rep, n, ref, refChecked)
			if err != nil {
				return 3, err.Error()
			}
			if ctx.Err() != nil {
				row.Notes = "interrupted"
				row.Pass = false
				row.Valid = false
				interrupted = true
			}
			if err := w.Summary(row); err != nil {
				return 3, err.Error()
			}
			if interrupted {
				break
			}
			if row.Pass && row.Valid && cfg.Mode == "churn" {
				passes[n]++
			}
			failed = failed || !row.Pass
			invalid = invalid || !row.Valid
			if cfg.Mode == "hold" && !row.Pass {
				break
			}
			if cfg.Mode == "hold" && len(seq) == 0 && cfg.Continue && cfg.Duration == 0 {
				seq = append(seq, n+cfg.Step)
			}
			// Other modes close every session at the end of a point.
			if cfg.Mode != "hold" && len(seq) > 0 && cfg.LevelRest > 0 {
				rest(cfg.LevelRest)
			}
		}
		if interrupted || (cfg.Mode == "hold" && failed) {
			break
		}
		if rep < cfg.Reps && cfg.Rest > 0 {
			rest(cfg.Rest)
		}
	}
	if cfg.Mode == "churn" {
		highest := 0
		for _, rate := range cfg.Levels {
			if passes[rate] == cfg.Reps {
				highest = rate
			}
		}
		msg = fmt.Sprintf("sustainable_open_rate=%d", highest)
	}
	switch {
	case interrupted:
		return 2, msg
	case failed:
		return 1, msg
	case invalid:
		return 2, msg
	default:
		return 0, msg
	}
}

// restUntilDrained sleeps minimum, then polls TIME-WAIT once a second until it is within 1 % of
// baseline (at least one socket) or 120 s have passed since the rest began (0006 criterion 34).
// Without a count on this platform the minimum is the whole rest.
func restUntilDrained(ctx context.Context, minimum time.Duration, baseline int, sample func() (int, bool), sleep func(context.Context, time.Duration) bool) {
	const poll, ceiling = time.Second, 120 * time.Second
	if minimum > 0 && !sleep(ctx, minimum) {
		return
	}
	allowance := max(1, baseline/100)
	for elapsed := minimum; elapsed < ceiling; elapsed += poll {
		if n, ok := sample(); !ok || n <= baseline+allowance {
			return
		}
		if !sleep(ctx, poll) {
			return
		}
	}
}

func sleepFor(ctx context.Context, d time.Duration) bool {
	_, ok := sched.SleepUntil(ctx, time.Now().Add(d))
	return ok
}

func validate(cfg Config) string {
	if cfg.Out == "" {
		return "hold: -out is required"
	}
	if len(cfg.Dests) == 0 {
		return "hold: -dest is required"
	}
	if cfg.Reps < 1 || cfg.Rest < 0 || cfg.LevelRest < 0 || cfg.HandshakeP99 <= 0 || cfg.EchoP99 <= 0 || cfg.LagP99 <= 0 {
		return "run: repetitions and thresholds must be positive and rest nonnegative"
	}
	if cfg.Mode != "hold" {
		return validateTraffic(cfg)
	}
	if cfg.Target < 1 || !positiveRate(cfg.OpenRate) || cfg.Payload < payload.FrameMin || cfg.Interval <= 0 {
		return "hold: target, open-rate, payload, interval and reps must be positive"
	}
	if cfg.Step < 1 {
		return "hold: step must be positive"
	}
	if cfg.Duration == 0 && cfg.StepHold <= 0 {
		return "hold: -step-hold must be positive"
	}
	return ""
}

func checkBudget(sessions, nSrc, nDest int, proxied bool) (int, string) {
	soft, hard, err := hostinfo.RaiseNofile()
	if err != nil {
		return 3, err.Error()
	}
	lo, hi, ok := hostinfo.EphemeralPorts()
	return budget(sessions, nSrc, nDest, proxied, soft, hard, ok, lo, hi)
}

func budget(sessions, nSrc, nDest int, proxied bool, soft, hard uint64, portsOK bool, lo, hi int) (int, string) {
	need := uint64(sessions + 64)
	if soft < need {
		return 3, fmt.Sprintf("RLIMIT_NOFILE soft %d hard %d, need %d", soft, hard, need)
	}
	// An unreadable range is not treated as exceeded: the check needs both
	// ends, and failing closed would reject every run on a host without them.
	if !portsOK {
		return 0, ""
	}
	ports := hi - lo + 1
	if !proxied {
		if per := maxPerPair(sessions, nSrc, nDest); per > ports {
			return 3, fmt.Sprintf("ephemeral ports %d-%d, sessions per pair %d", lo, hi, per)
		}
		return 0, ""
	}
	// Every generator socket targets the one proxy address, and the proxy dials
	// every destination from its one address, so each side shares a single peer.
	if per := ceilDiv(sessions, nSrc); per > ports {
		return 3, fmt.Sprintf("ephemeral ports %d-%d, sessions per source to the proxy %d", lo, hi, per)
	}
	if per := ceilDiv(sessions, nDest); per > ports {
		return 3, fmt.Sprintf("ephemeral ports %d-%d, sessions per destination from the proxy %d", lo, hi, per)
	}
	return 0, ""
}

func ceilDiv(n, d int) int {
	if d < 1 {
		d = 1
	}
	return (n + d - 1) / d
}

func maxPerPair(sessions, nSrc, nDest int) int {
	if nSrc < 1 {
		nSrc = 1
	}
	if nDest < 1 {
		nDest = 1
	}
	counts := map[[2]int]int{}
	max := 0
	for i := 0; i < sessions; i++ {
		k := [2]int{i % nSrc, i % nDest}
		counts[k]++
		if counts[k] > max {
			max = counts[k]
		}
	}
	return max
}

func levelList(cfg Config) []int {
	if cfg.Mode != "" && cfg.Mode != "hold" {
		return cfg.Levels
	}
	if cfg.Duration != 0 {
		return []int{cfg.Target}
	}
	var out []int
	for n := cfg.Step; n < cfg.Target; n += cfg.Step {
		out = append(out, n)
	}
	return append(out, cfg.Target)
}

func loadRef(path string) (map[results.RefKey]results.SummaryRow, bool, error) {
	if path == "" {
		return nil, false, nil
	}
	ref, err := results.ReadReference(path)
	if err != nil {
		if os.IsNotExist(err) {
			return map[results.RefKey]results.SummaryRow{}, true, nil
		}
		return nil, false, err
	}
	return ref, true, nil
}

func toParams(cfg Config) results.Params {
	warmup, sustain, perRate := 0.0, 0.0, 0.0
	if cfg.bulk() {
		warmup = cfg.Warmup.Seconds()
	}
	if cfg.bulk() || cfg.Mode == "rr" {
		sustain = cfg.Sustain.Seconds()
	}
	if cfg.Mode == "churn" {
		perRate = cfg.PerRate.Seconds()
	}
	var dests []string
	for _, d := range cfg.Dests {
		dests = append(dests, destAddress(d))
	}
	var srcs []string
	for _, s := range cfg.Srcs {
		srcs = append(srcs, s.String())
	}
	dur := cfg.Duration.Seconds()
	if cfg.Duration < 0 {
		dur = -1
	}
	return results.Params{
		Test: cfg.Test, Variant: cfg.Variant, Mode: cfg.Mode, Direct: cfg.Proxy == "",
		Proxy: cfg.Proxy, Dest: dests, Src: srcs, Target: cfg.Target, Step: cfg.Step,
		OpenRate: cfg.OpenRate, StepHoldSeconds: cfg.StepHold.Seconds(), Continue: cfg.Continue,
		ExpectCap: cfg.ExpectCap, Payload: cfg.Payload, IntervalSeconds: cfg.Interval.Seconds(),
		DurationSeconds: dur, Reps: cfg.Reps, Seed: cfg.Seed,
		HandshakeP99ms: cfg.HandshakeP99.Milliseconds(), EchoP99ms: cfg.EchoP99.Milliseconds(),
		LagP99ms: cfg.LagP99.Milliseconds(), CoreMax: cfg.CoreMax, RefRatio: cfg.RefRatio,
		Levels: cfg.Levels, RRRate: cfg.RRRate, Verify: cfg.Verify,
		Warmup: warmup, Sustain: sustain, PerRate: perRate,
		Probe: destAddress(cfg.Probe),
	}
}

type pointStats struct {
	established, rejected                        atomic.Uint64
	failConnect, failMethod, failAuth, failOther atomic.Uint64
	failReply                                    [8]atomic.Uint64
	closed, mismatch, rampTimeout                atomic.Uint64
	bytesDown, bytesUp                           atomic.Uint64
	addrExhausted, emfile, connectTimeout        atomic.Bool
}

func (s *pointStats) fails() uint64 {
	n := s.failConnect.Load() + s.failMethod.Load() + s.failAuth.Load() + s.failOther.Load()
	for i := range s.failReply {
		n += s.failReply[i].Load()
	}
	return n
}

type metrics struct {
	tcp, method, auth, request, handshake, latency, lag *hdr.Recorder
}

func newMetrics() *metrics {
	return &metrics{
		tcp: hdr.NewRecorder(), method: hdr.NewRecorder(), auth: hdr.NewRecorder(),
		request: hdr.NewRecorder(), handshake: hdr.NewRecorder(),
		latency: hdr.NewRecorder(), lag: hdr.NewRecorder(),
	}
}

func runPoint(ctx context.Context, cfg Config, w *results.Writer, id string, rep, n int, ref map[results.RefKey]results.SummaryRow, refChecked bool) (results.SummaryRow, error) {
	pointCtx, cancel := context.WithCancel(ctx)
	defer cancel()
	var st pointStats
	m := newMetrics()
	telemetry := newPointTelemetry(ctx, cfg)
	var issued atomic.Int64
	var wg, handshakes sync.WaitGroup
	start := time.Now()
	rng := rand.New(rand.NewSource(cfg.Seed + int64(rep)*1_000_003 + int64(n)))
	point := fmt.Sprintf("%d", n)
	proxied := cfg.Proxy != ""
	load := newTrafficPoint(pointCtx, cfg, n)
	total, rate := scheduledOpens(cfg, n)

	tickStop := make(chan struct{})
	tickDone := make(chan struct{})
	var seriesErr error
	sec := 0
	go func() {
		defer close(tickDone)
		ticker := time.NewTicker(time.Second)
		defer ticker.Stop()
		for {
			select {
			case <-tickStop:
				return
			case <-ticker.C:
				sec++
				if err := writeSecond(ctx, w, id, rep, proxied, point, sec, &st, m, telemetry); err != nil {
					seriesErr = err
					cancel()
					return
				}
			}
		}
	}()

	for i := 0; i < total; i++ {
		when := start.Add(time.Duration(float64(time.Second) * float64(i) / rate))
		lag, ok := sched.SleepUntil(pointCtx, when)
		if !ok {
			break
		}
		m.lag.Record(int64(lag))
		issued.Add(1)
		var phase time.Duration
		if cfg.Mode == "hold" {
			phase = time.Duration(rng.Int63n(int64(cfg.Interval)))
		}
		dst := cfg.Dests[i%len(cfg.Dests)]
		if cfg.bulk() && i == n {
			dst = cfg.Probe
		}
		var local *net.TCPAddr
		if len(cfg.Srcs) > 0 {
			local = cfg.Srcs[i%len(cfg.Srcs)]
		}
		wg.Add(1)
		handshakes.Add(1)
		go func(i int, when time.Time, phase time.Duration, dst socks5c.Dest, local *net.TCPAddr) {
			defer wg.Done()
			if cfg.Mode == "hold" {
				runSession(pointCtx, cfg, &st, m, i, when, phase, dst, local, &handshakes)
				return
			}
			conn := dialSession(pointCtx, cfg, &st, m, when, dst, local)
			handshakes.Done()
			if conn != nil {
				load.session(pointCtx, cfg, &st, m, i, conn)
			}
		}(i, when, phase, dst, local)
	}
	// The hold starts once every open has a reply, so a slow handshake is
	// measured instead of being cut off by the step timer.
	if cfg.Mode == "churn" {
		_, _ = sched.SleepUntil(pointCtx, start.Add(cfg.PerRate))
	}
	handshakes.Wait()
	load.measure(pointCtx, cfg, telemetry)
	telemetry.windowPct, telemetry.windowOK = telemetry.windowCPU.BusyPct()
	cancel()
	close(tickStop)
	<-tickDone
	if seriesErr == nil {
		seriesErr = writeSecond(ctx, w, id, rep, proxied, point, sec+1, &st, m, telemetry)
	}
	wg.Wait()
	if seriesErr != nil {
		return results.SummaryRow{}, seriesErr
	}
	row, err := finishPoint(w, cfg, id, rep, n, int(issued.Load()), &st, m, ref, refChecked, telemetry, load)
	return row, err
}

func holdFor(ctx context.Context, cfg Config) {
	if cfg.Duration < 0 {
		<-ctx.Done()
		return
	}
	hold := cfg.StepHold
	if cfg.Duration > 0 {
		hold = cfg.Duration
	}
	timer := time.NewTimer(hold)
	defer timer.Stop()
	select {
	case <-ctx.Done():
	case <-timer.C:
	}
}

func dialSession(ctx context.Context, cfg Config, st *pointStats, m *metrics, scheduled time.Time, dst socks5c.Dest, local *net.TCPAddr) net.Conn {
	sc := &socks5c.Config{
		Proxy: cfg.Proxy, User: cfg.User, Pass: cfg.Pass, Timeout: dialTimeout(cfg),
		LocalAddr: local, ExpectCap: cfg.ExpectCap != nil,
	}
	c, res := socks5c.Dial(ctx, sc, dst, scheduled)
	recordHandshake(m, res)
	if errors.Is(res.Err, syscall.EMFILE) || errors.Is(res.Err, syscall.ENFILE) {
		st.emfile.Store(true)
		st.failOther.Add(1)
		return nil
	}
	if errors.Is(res.Err, syscall.EADDRNOTAVAIL) {
		st.addrExhausted.Store(true)
	}
	switch res.Outcome {
	case socks5c.OK:
		if c == nil {
			st.failOther.Add(1)
			return nil
		}
		st.established.Add(1)
		return c
	case socks5c.RejectedByCap:
		st.rejected.Add(1)
		return nil
	case socks5c.FailConnect:
		var netErr net.Error
		if errors.As(res.Err, &netErr) && netErr.Timeout() {
			st.connectTimeout.Store(true)
		}
		st.failConnect.Add(1)
		return nil
	case socks5c.FailMethod:
		st.failMethod.Add(1)
		return nil
	case socks5c.FailAuth:
		st.failAuth.Add(1)
		return nil
	case socks5c.FailReply:
		if res.Reply >= 1 && res.Reply <= 8 {
			st.failReply[res.Reply-1].Add(1)
		} else {
			st.failOther.Add(1)
		}
		return nil
	default:
		st.failOther.Add(1)
		return nil
	}
}

func runSession(ctx context.Context, cfg Config, st *pointStats, m *metrics, id int, scheduled time.Time, phase time.Duration, dst socks5c.Dest, local *net.TCPAddr, handshakes *sync.WaitGroup) {
	c := dialSession(ctx, cfg, st, m, scheduled, dst, local)
	handshakes.Done()
	if c == nil {
		return
	}
	defer c.Close()
	sctx, cancel := context.WithCancel(ctx)
	defer cancel()
	go func() {
		<-sctx.Done()
		if ctx.Err() != nil {
			if tc, ok := c.(*net.TCPConn); ok {
				_ = tc.CloseWrite()
				// A proxy that never closes after our FIN must not hang the ramp-down.
				_ = tc.SetReadDeadline(time.Now().Add(dialTimeout(cfg)))
				return
			}
		}
		_ = c.Close()
	}()
	var writers sync.WaitGroup
	writers.Add(1)
	go func() {
		defer writers.Done()
		writeHeartbeats(sctx, c, cfg, st, m, uint32(id), phase)
	}()
	readHeartbeats(sctx, c, cfg, st, m, uint32(id))
	cancel()
	writers.Wait()
}

func writeHeartbeats(ctx context.Context, c net.Conn, cfg Config, st *pointStats, m *metrics, id uint32, phase time.Duration) {
	s := sched.Schedule{Start: time.Now(), Phase: phase, Interval: cfg.Interval}
	buf := make([]byte, cfg.Payload)
	for k := int64(0); ; k++ {
		lag, ok := sched.SleepUntil(ctx, s.At(k))
		if !ok {
			return
		}
		m.lag.Record(int64(lag))
		payload.Encode(buf, id, uint64(k), s.At(k))
		if err := writeFull(c, buf); err != nil {
			return
		}
		st.bytesUp.Add(uint64(len(buf)))
	}
}

func readHeartbeats(ctx context.Context, c net.Conn, cfg Config, st *pointStats, m *metrics, id uint32) {
	buf := make([]byte, cfg.Payload)
	for seq := uint64(0); ; seq++ {
		if _, err := io.ReadFull(c, buf); err != nil {
			if ctx.Err() != nil {
				var ne net.Error
				if errors.As(err, &ne) && ne.Timeout() {
					st.rampTimeout.Add(1)
				}
				return
			}
			st.closed.Add(1)
			return
		}
		st.bytesDown.Add(uint64(len(buf)))
		when, ok := payload.Verify(buf, id, seq)
		if !ok {
			st.mismatch.Add(1)
			return
		}
		m.latency.Record(time.Since(when).Nanoseconds())
	}
}

func recordHandshake(m *metrics, res socks5c.Result) {
	t := res.T
	recordSpan(m.tcp, t.Scheduled, t.Connected)
	recordSpan(m.method, t.Connected, t.Method)
	recordSpan(m.auth, t.Method, t.Auth)
	from := t.Auth
	if from.IsZero() {
		from = t.Method
	}
	recordSpan(m.request, from, t.Reply)
	recordSpan(m.handshake, t.Scheduled, t.Reply)
}

func recordSpan(r *hdr.Recorder, from, to time.Time) {
	if from.IsZero() || to.IsZero() {
		return
	}
	d := to.Sub(from)
	if d < 0 {
		d = 0
	}
	r.Record(int64(d))
}

func finishPoint(w *results.Writer, cfg Config, id string, rep, n, issued int, st *pointStats, m *metrics, ref map[results.RefKey]results.SummaryRow, refChecked bool, telemetry *pointTelemetry, load *trafficPoint) (results.SummaryRow, error) {
	hand := drain(m.handshake)
	echo := drain(m.latency)
	lag := drain(m.lag)
	for _, item := range []struct {
		name string
		h    *hdr.Histogram
	}{
		{"tcp_connect", drain(m.tcp)},
		{"method", drain(m.method)},
		{"auth", drain(m.auth)},
		{"request", drain(m.request)},
		{"handshake", hand},
		{"latency", echo},
		{"schedule_lag", lag},
	} {
		if err := w.Hist(fmt.Sprintf("%d", n), rep, item.name, item.h); err != nil {
			return results.SummaryRow{}, err
		}
	}
	row := results.SummaryRow{
		RunID: id, Point: fmt.Sprintf("%d", n), Rep: rep, Proxied: cfg.Proxy != "",
		Test: cfg.Test, Variant: cfg.Variant, Workload: cfg.Mode, Payload: cfg.Payload,
		SessionsTarget: n, Scheduled: uint64(issued),
		Established: st.established.Load(), Rejected: st.rejected.Load(),
		FailConnect: st.failConnect.Load(), FailMethod: st.failMethod.Load(),
		FailAuth: st.failAuth.Load(), FailOther: st.failOther.Load(),
		ClosedUnexpected: st.closed.Load(), PayloadMismatch: st.mismatch.Load(),
		HandshakeP50: usAt(hand, 50), HandshakeP99: usAt(hand, 99), HandshakeMax: usMax(hand),
		EchoP50: usAt(echo, 50), EchoP99: usAt(echo, 99), EchoMax: usMax(echo),
		LagP99: usAt(lag, 99),
	}
	load.results(cfg, n, &row)
	for i := range row.FailReply {
		row.FailReply[i] = st.failReply[i].Load()
	}
	criterion := firstFailure(cfg, row, nsAt(hand, 99), nsAt(echo, 99), hand.Count() > 0, echo.Count() > 0)
	row.Pass = criterion == ""
	row.Valid = true
	if criterion != "" {
		row.Notes = criterion + " " + telemetry.cause(criterion, st)
	}
	var invalid string
	switch {
	case st.emfile.Load():
		row.Pass = true
		row.Notes = ""
		invalid = "gen-emfile"
	case cfg.Test != "smoke" || refChecked:
		if refChecked || row.Proxied {
			key := results.RefKey{Test: cfg.Test, Variant: cfg.Variant, Workload: row.Workload, Payload: cfg.Payload, SessionsTarget: n, Rep: rep}
			direct, ok := ref[key]
			invalid = row.CheckReference(direct, ok, cfg.RefRatio)
		}
	}
	p7 := telemetry.validity(cfg.CoreMax)
	if lag.Count() > 0 && nsAt(lag, 99) > cfg.LagP99 {
		p7 = "P7 schedule-lag"
	}
	if invalid == "" && cfg.Mode == "bulk-up" && !load.sinkOK {
		invalid = "sink-stats"
	}
	if invalid == "" && p7 != "" {
		if cfg.Test != "smoke" || refChecked {
			invalid = p7
		} else {
			row.Notes = strings.TrimSpace(row.Notes + " " + p7)
		}
	}
	if invalid != "" {
		row.Valid = false
		row.Notes = strings.TrimSpace(row.Notes + " " + invalid)
	}
	// Ramp-down starts after the window, so a missing close is recorded, not scored.
	if n := st.rampTimeout.Load(); n > 0 {
		row.Notes = strings.TrimSpace(fmt.Sprintf("%s rampdown-timeout %d", row.Notes, n))
	}
	return row, nil
}

func drain(r *hdr.Recorder) *hdr.Histogram {
	r.Rotate()
	return r.Window()
}

func firstFailure(cfg Config, row results.SummaryRow, handP99, echoP99 time.Duration, haveHand, haveEcho bool) string {
	fails := row.FailConnect + row.FailMethod + row.FailAuth + row.FailOther
	for _, n := range row.FailReply {
		fails += n
	}
	var wantRej uint64
	if cfg.ExpectCap != nil && row.Scheduled > uint64(*cfg.ExpectCap) {
		wantRej = row.Scheduled - uint64(*cfg.ExpectCap)
	}
	p1 := fails == 0 && row.Established+row.Rejected == row.Scheduled
	if cfg.ExpectCap != nil {
		p1 = p1 && row.Rejected == wantRej
	} else {
		p1 = p1 && row.Rejected == 0
	}
	p5 := handP99 <= cfg.HandshakeP99
	if cfg.Proxy != "" && row.Established > 0 && !haveHand {
		p5 = false
	}
	p6 := cfg.Mode == "churn" || echoP99 <= cfg.EchoP99
	if cfg.Mode != "churn" && row.Established > 0 && !haveEcho {
		p6 = false
	}
	switch {
	case !p1:
		return "P1"
	case row.PayloadMismatch != 0:
		return "P3"
	case row.ClosedUnexpected != 0:
		return "P4"
	case !p5:
		return "P5"
	case !p6:
		return "P6"
	default:
		return ""
	}
}

func writeSecond(ctx context.Context, w *results.Writer, id string, rep int, proxied bool, point string, sec int, st *pointStats, m *metrics, telemetry *pointTelemetry) error {
	lat := m.latency.Rotate()
	lag := m.lag.Rotate()
	row := results.SeriesRow{
		RunID: id, Point: point, Rep: rep, Proxied: proxied, TSec: sec,
		Established: st.established.Load(),
		Opens:       st.established.Load() + st.rejected.Load() + st.fails(),
		Failures:    st.fails(),
		BytesDown:   st.bytesDown.Load(), BytesUp: st.bytesUp.Load(),
		LatencyP50: usAt(lat, 50), LatencyP99: usAt(lat, 99), LagP99: usAt(lag, 99),
	}
	telemetry.sample(ctx, &row)
	return w.Second(row)
}

func usAt(h *hdr.Histogram, p float64) uint64 {
	v := nsAt(h, p)
	if v <= 0 {
		return 0
	}
	return uint64(v) / 1000
}

func usMax(h *hdr.Histogram) uint64 {
	if h == nil || h.Count() == 0 {
		return 0
	}
	v := h.Max()
	if v <= 0 {
		return 0
	}
	return uint64(v) / 1000
}

func nsAt(h *hdr.Histogram, p float64) time.Duration {
	if h == nil || h.Count() == 0 {
		return 0
	}
	v := h.ValueAtPercentile(p)
	if v <= 0 {
		return 0
	}
	return time.Duration(v)
}

func dialTimeout(cfg Config) time.Duration {
	if cfg.DialTimeout > 0 {
		return cfg.DialTimeout
	}
	return 15 * time.Second
}

func shortCommit() string {
	out, err := exec.Command("git", "rev-parse", "--short=7", "HEAD").Output()
	if err != nil {
		return "unknown"
	}
	s := strings.TrimSpace(string(out))
	if s == "" {
		return "unknown"
	}
	return s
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
			return io.ErrShortWrite
		}
	}
	return nil
}
