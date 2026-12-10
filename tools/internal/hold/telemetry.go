package hold

import (
	"bufio"
	"context"
	"io"
	"math"
	"net"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hostinfo"
	"github.com/urielsv/ProxySOCKS5/tools/internal/results"
)

type pointTelemetry struct {
	generator, windowCPU *hostinfo.CPUSampler
	mockMu               sync.Mutex
	mockAddrs            []string
	mockArea             []float64
	mockOK               bool
	start, last          time.Time

	windowPct float64
	windowOK  bool

	pid                                     int
	proxy                                   hostinfo.ProcSample
	fdLimit                                 uint64
	overflows                               uint64
	listenOK                                bool
	startRSS                                uint64
	nearFDLimit, backlog, busyProxy, memory bool
}

func newPointTelemetry(ctx context.Context, cfg Config) *pointTelemetry {
	t := &pointTelemetry{
		generator: hostinfo.NewCPUSampler(""), windowCPU: hostinfo.NewCPUSampler(""),
		mockAddrs: cfg.MockStats, mockArea: make([]float64, len(cfg.MockStats)),
		pid: cfg.ProxyPID,
	}
	t.mockOK = true
	t.sampleMocks(ctx, &results.SeriesRow{})
	t.generator.MaxBusyPct()
	t.windowCPU.MaxBusyPct()
	t.proxy = hostinfo.SampleProc("", t.pid, nil)
	t.startRSS = t.proxy.RSS
	t.overflows, t.listenOK = hostinfo.ListenOverflows("", t.pid)
	if limit := hostinfo.ProcessNofile("", t.pid); limit != nil {
		t.fdLimit, _ = strconv.ParseUint(limit.Soft, 10, 64)
	}
	return t
}

func (t *pointTelemetry) sample(ctx context.Context, row *results.SeriesRow) {
	row.GenCore, row.GenCoreOK = t.generator.BusyPct()

	t.proxy = hostinfo.SampleProc("", t.pid, &t.proxy)
	row.ProxyCPU, row.ProxyCPUOK = t.proxy.CPUPct, t.proxy.CPUOK
	row.ProxyRSS, row.ProxyRSSOK = t.proxy.RSS, t.proxy.RSSOK
	row.ProxyFDs, row.ProxyFDsOK = t.proxy.FDs, t.proxy.FDsOK
	overflows, ok := hostinfo.ListenOverflows("", t.pid)
	row.ListenOverflows, row.ListenOK = overflows, ok
	row.TimeWait, row.TimeWaitOK = hostinfo.TimeWait("", t.pid)
	t.backlog = t.backlog || (t.pid > 0 && ok && t.listenOK && overflows > t.overflows)
	t.nearFDLimit = t.nearFDLimit || (t.proxy.FDsOK && t.fdLimit > 0 && float64(t.proxy.FDs) >= 0.95*float64(t.fdLimit))
	t.busyProxy = t.busyProxy || (t.proxy.CPUOK && t.proxy.CPUPct >= 95)
	t.memory = t.memory || t.proxy.Missing || (t.proxy.RSSOK && t.startRSS > 0 && float64(t.proxy.RSS) > 1.5*float64(t.startRSS))
	t.sampleMocks(ctx, row)
}

type mockReading struct {
	core   float64
	coreOK bool
	sink   uint64
	sinkOK bool
}

func (t *pointTelemetry) sampleMocks(ctx context.Context, row *results.SeriesRow) (uint64, bool) {
	// Every stats read resets the mock's CPU baseline. Share polling with
	// the bulk-up window boundaries so those reads also count for P7.
	t.mockMu.Lock()
	defer t.mockMu.Unlock()
	at := time.Now()
	readings := make([]mockReading, len(t.mockAddrs))
	var wg sync.WaitGroup
	for i, addr := range t.mockAddrs {
		wg.Add(1)
		go func() {
			defer wg.Done()
			stats := mockStats(ctx, addr)
			core, coreErr := strconv.ParseFloat(stats["core_max_pct"], 64)
			sink, sinkErr := strconv.ParseUint(stats["sink_bytes_in"], 10, 64)
			readings[i] = mockReading{core, coreErr == nil && core >= 0 && !math.IsInf(core, 0), sink, sinkErr == nil}
		}()
	}
	wg.Wait()
	var seconds float64
	if t.start.IsZero() {
		t.start = at
	} else {
		seconds = at.Sub(t.last).Seconds()
	}
	t.last = at
	row.MockCoreOK = len(readings) > 0
	sinkOK := row.MockCoreOK
	var sink uint64
	for i, sample := range readings {
		if sample.coreOK {
			t.mockArea[i] += sample.core * seconds
			row.MockCore = math.Max(row.MockCore, sample.core)
		} else {
			row.MockCoreOK = false
		}
		if !sample.sinkOK || sample.sink > math.MaxUint64-sink {
			sinkOK = false
		} else {
			sink += sample.sink
		}
	}
	t.mockOK = t.mockOK && row.MockCoreOK
	return sink, sinkOK
}

func mockStats(ctx context.Context, addr string) map[string]string {
	dialer := net.Dialer{Timeout: 250 * time.Millisecond}
	conn, err := dialer.DialContext(ctx, "tcp", addr)
	if err != nil {
		return nil
	}
	defer conn.Close()
	if err := conn.SetReadDeadline(time.Now().Add(250 * time.Millisecond)); err != nil {
		return nil
	}
	stats := make(map[string]string)
	scanner := bufio.NewScanner(io.LimitReader(conn, 4096))
	for scanner.Scan() {
		name, raw, ok := strings.Cut(scanner.Text(), " ")
		if ok {
			stats[name] = strings.TrimSpace(raw)
		}
	}
	if scanner.Err() != nil {
		return nil
	}
	return stats
}

func (t *pointTelemetry) validity(coreMax float64) string {
	if !t.mockOK {
		return "mock-stats"
	}
	if !t.windowOK || t.windowPct > coreMax {
		return "P7 generator-cpu"
	}
	elapsed := t.last.Sub(t.start).Seconds()
	for _, area := range t.mockArea {
		if elapsed > 0 && area/elapsed > coreMax {
			return "P7 mock-cpu"
		}
	}
	return ""
}

func (t *pointTelemetry) cause(criterion string, st *pointStats) string {
	switch {
	case st.connectTimeout.Load() && t.nearFDLimit:
		return "EMFILE"
	case t.backlog:
		return "listen-backlog"
	case st.addrExhausted.Load():
		return "ephemeral-ports"
	case (criterion == "P5" || criterion == "P6") && t.busyProxy:
		return "event-loop"
	case t.memory:
		return "memory"
	default:
		return "unknown"
	}
}
