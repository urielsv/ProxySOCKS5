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
	t.mockOK = t.pollMocks(ctx, 0, &results.SeriesRow{})
	t.start = time.Now()
	t.last = t.start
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

func (t *pointTelemetry) sample(ctx context.Context, now time.Time, row *results.SeriesRow) {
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
	if !t.pollMocks(ctx, now.Sub(t.last).Seconds(), row) {
		t.mockOK = false
	}
	t.last = now
}

func (t *pointTelemetry) pollMocks(ctx context.Context, seconds float64, row *results.SeriesRow) bool {
	type reading struct {
		value float64
		ok    bool
	}
	readings := make([]reading, len(t.mockAddrs))
	var wg sync.WaitGroup
	for i, addr := range t.mockAddrs {
		wg.Add(1)
		go func(i int, addr string) {
			defer wg.Done()
			readings[i].value, readings[i].ok = mockCPU(ctx, addr)
		}(i, addr)
	}
	wg.Wait()
	for i, sample := range readings {
		if !sample.ok {
			return false
		}
		t.mockArea[i] += sample.value * seconds
		row.MockCore = math.Max(row.MockCore, sample.value)
	}
	row.MockCoreOK = len(readings) != 0
	return row.MockCoreOK
}

func mockCPU(ctx context.Context, addr string) (float64, bool) {
	dialer := net.Dialer{Timeout: 250 * time.Millisecond}
	conn, err := dialer.DialContext(ctx, "tcp", addr)
	if err != nil {
		return 0, false
	}
	defer conn.Close()
	if err := conn.SetReadDeadline(time.Now().Add(250 * time.Millisecond)); err != nil {
		return 0, false
	}
	scanner := bufio.NewScanner(io.LimitReader(conn, 4096))
	for scanner.Scan() {
		name, raw, ok := strings.Cut(scanner.Text(), " ")
		if ok && name == "core_max_pct" {
			value, err := strconv.ParseFloat(strings.TrimSpace(raw), 64)
			return value, err == nil && value >= 0 && !math.IsInf(value, 0)
		}
	}
	return 0, false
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
