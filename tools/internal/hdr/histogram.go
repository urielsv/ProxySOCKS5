// Package hdr is an HdrHistogram: 2048 sub-buckets per power of two,
// three significant digits, so a recorded value is within 0.1 % of the bucket
// that holds it. Counts update atomically so Record is safe across goroutines.
package hdr

import (
	"fmt"
	"io"
	"math"
	"math/bits"
	"runtime"
	"sync"
	"sync/atomic"
	"time"
)

// Histogram counts values in [lowest, highest]. Values above highest share the
// top bucket and still update Max.
type Histogram struct {
	lowest  int64
	highest int64

	unitMagnitude         int
	subBucketHalfCountMag int
	subBucketHalfCount    int
	subBucketMask         uint64

	counts []uint64
	total  atomic.Uint64
	max    atomic.Int64
}

// New builds a histogram. lowest and highest are inclusive bounds in the same
// unit the caller records (nanoseconds for the load generator). sigFigs is the
// number of significant decimal digits, 1 through 5.
func New(lowest, highest int64, sigFigs int) *Histogram {
	if lowest < 1 || highest < lowest*2 || sigFigs < 1 || sigFigs > 5 {
		panic(fmt.Sprintf("hdr: invalid range lowest=%d highest=%d sigFigs=%d", lowest, highest, sigFigs))
	}
	largest := int64(2 * math.Pow10(sigFigs))
	subBucketCountMag := ceilLog2(uint64(largest))
	halfMag := subBucketCountMag - 1
	unitMag := floorLog2(uint64(lowest))
	subBucketCount := 1 << (halfMag + 1)
	half := subBucketCount / 2
	mask := uint64(subBucketCount-1) << unitMag

	// Half of each bucket overlaps the previous one, so the array is
	// (buckets+1) * (subBucketCount/2), not subBucketCount per bucket.
	smallest := int64(subBucketCount) << unitMag
	buckets := 1
	for smallest <= highest {
		if smallest > math.MaxInt64/2 {
			buckets++
			break
		}
		smallest <<= 1
		buckets++
	}
	h := &Histogram{
		lowest:                lowest,
		highest:               highest,
		unitMagnitude:         unitMag,
		subBucketHalfCountMag: halfMag,
		subBucketHalfCount:    half,
		subBucketMask:         mask,
		counts:                make([]uint64, (buckets+1)*half),
	}
	h.max.Store(-1)
	return h
}

// Record adds v. Safe for concurrent callers. v > highest clamps into the top
// bucket; Max still stores v. Negative values are ignored.
func (h *Histogram) Record(v int64) {
	if v < 0 {
		return
	}
	idx := h.countsIndex(v)
	atomic.AddUint64(&h.counts[idx], 1)
	h.total.Add(1)
	raiseMax(&h.max, v)
}

// Merge adds o's counts into h. o is unchanged. The two histograms must share a layout.
func (h *Histogram) Merge(o *Histogram) {
	if o == nil || len(o.counts) != len(h.counts) {
		panic("hdr: merge of different histograms")
	}
	for i := range o.counts {
		c := atomic.LoadUint64(&o.counts[i])
		if c != 0 {
			atomic.AddUint64(&h.counts[i], c)
		}
	}
	h.total.Add(o.total.Load())
	raiseMax(&h.max, o.max.Load())
}

// Reset zeroes the histogram.
func (h *Histogram) Reset() {
	for i := range h.counts {
		atomic.StoreUint64(&h.counts[i], 0)
	}
	h.total.Store(0)
	h.max.Store(-1)
}

// Count is the number of recorded values.
func (h *Histogram) Count() uint64 { return h.total.Load() }

// Max is the largest value passed to Record, including values above highest.
// It is 0 when nothing has been recorded.
func (h *Histogram) Max() int64 {
	m := h.max.Load()
	if m < 0 {
		return 0
	}
	return m
}

// ValueAtPercentile returns the bucket value at percentile p in [0, 100].
func (h *Histogram) ValueAtPercentile(p float64) int64 {
	total := h.Count()
	if total == 0 {
		return 0
	}
	if p < 0 {
		p = 0
	}
	if p > 100 {
		p = 100
	}
	threshold := uint64(math.Ceil(p / 100 * float64(total)))
	if threshold < 1 {
		threshold = 1
	}
	if threshold > total {
		threshold = total
	}
	var cum uint64
	for i := range h.counts {
		cum += atomic.LoadUint64(&h.counts[i])
		if cum >= threshold {
			return h.valueAt(i)
		}
	}
	return h.Max()
}

// WriteHgrm writes the HdrHistogram percentile text. unitDivisor scales values
// (1 keeps the recorded unit). Lines starting with '#' are the summary footer.
func (h *Histogram) WriteHgrm(w io.Writer, unitDivisor float64) error {
	if unitDivisor == 0 {
		unitDivisor = 1
	}
	if _, err := fmt.Fprintf(w, "%12s %14s %10s %14s\n\n",
		"Value", "Percentile", "TotalCount", "1/(1-Percentile)"); err != nil {
		return err
	}
	total := h.Count()
	var cum uint64
	var sum, sumSq float64
	for i := range h.counts {
		c := atomic.LoadUint64(&h.counts[i])
		if c == 0 {
			continue
		}
		cum += c
		raw := float64(h.valueAt(i))
		sum += raw * float64(c)
		sumSq += raw * raw * float64(c)
		pct := 1.0
		if total > 0 {
			pct = float64(cum) / float64(total)
		}
		scaled := raw / unitDivisor
		var err error
		if pct >= 1 {
			_, err = fmt.Fprintf(w, "%12.12f %2.12f %10d %14s\n", scaled, 1.0, cum, "Infinity")
		} else {
			_, err = fmt.Fprintf(w, "%12.12f %2.12f %10d %14.2f\n", scaled, pct, cum, 1/(1-pct))
		}
		if err != nil {
			return err
		}
	}
	mean, stddev := 0.0, 0.0
	if total > 0 {
		meanRaw := sum / float64(total)
		variance := sumSq/float64(total) - meanRaw*meanRaw
		if variance < 0 {
			variance = 0
		}
		mean = meanRaw / unitDivisor
		stddev = math.Sqrt(variance) / unitDivisor
	}
	buckets := len(h.counts)/h.subBucketHalfCount - 1
	if _, err := fmt.Fprintf(w, "#[Mean    = %12.3f, StdDeviation   = %12.3f]\n", mean, stddev); err != nil {
		return err
	}
	if _, err := fmt.Fprintf(w, "#[Max     = %12.3f, Total count    = %12d]\n", float64(h.Max())/unitDivisor, total); err != nil {
		return err
	}
	_, err := fmt.Fprintf(w, "#[Buckets = %12d, SubBuckets     = %12d]\n", buckets, h.subBucketHalfCount*2)
	return err
}

func (h *Histogram) countsIndex(value int64) int {
	if value > h.highest {
		value = h.highest
	}
	bucket := h.bucketIndex(value)
	var sub int
	if bucket < 0 {
		bucket = 0
		sub = int(uint64(value) >> h.unitMagnitude)
	} else {
		sub = int(uint64(value) >> (bucket + h.unitMagnitude))
	}
	idx := h.indexFor(bucket, sub)
	if idx < 0 {
		return 0
	}
	if idx >= len(h.counts) {
		return len(h.counts) - 1
	}
	return idx
}

func (h *Histogram) bucketIndex(value int64) int {
	bitLen := 64 - bits.LeadingZeros64(uint64(value)|h.subBucketMask)
	return bitLen - h.unitMagnitude - (h.subBucketHalfCountMag + 1)
}

func (h *Histogram) indexFor(bucket, sub int) int {
	base := (bucket + 1) << h.subBucketHalfCountMag
	return base + sub - h.subBucketHalfCount
}

func (h *Histogram) valueAt(index int) int64 {
	bucket := (index >> h.subBucketHalfCountMag) - 1
	sub := (index & (h.subBucketHalfCount - 1)) + h.subBucketHalfCount
	if bucket < 0 {
		sub = index
		bucket = 0
	}
	// Highest value that shares this bucket. One wider than the lowest, so a
	// reported percentile sits within a bucket of every sample it stands for.
	shift := bucket + h.unitMagnitude
	low := int64(sub) << shift
	if shift >= 62 {
		return low
	}
	return low + (int64(1) << shift) - 1
}

func raiseMax(m *atomic.Int64, v int64) {
	for {
		cur := m.Load()
		if v <= cur || m.CompareAndSwap(cur, v) {
			return
		}
	}
}

func floorLog2(v uint64) int {
	if v <= 1 {
		return 0
	}
	return 63 - bits.LeadingZeros64(v)
}

func ceilLog2(v uint64) int {
	if v <= 1 {
		return 0
	}
	lg := floorLog2(v)
	if v == 1<<lg {
		return lg
	}
	return lg + 1
}

// Recorder keeps the current second and a cumulative window.
// A Record that loaded the active histogram just before Rotate still lands in
// that histogram, and the window merge waits until that Record has finished.
type Recorder struct {
	mu       sync.Mutex
	active   atomic.Pointer[Histogram]
	window   *Histogram
	inFlight atomic.Int64
	lowest   int64
	highest  int64
	sigFigs  int
}

// NewRecorder records nanoseconds up to 1 h at 3 significant digits.
// The unit is 1 ns: 0.1 % of 1 µs is 1 ns, so the guarantee holds from 1 µs.
func NewRecorder() *Recorder {
	const (
		lowest  = int64(1)
		highest = int64(time.Hour)
		sigs    = 3
	)
	r := &Recorder{window: New(lowest, highest, sigs), lowest: lowest, highest: highest, sigFigs: sigs}
	r.active.Store(New(lowest, highest, sigs))
	return r
}

// Record adds v to the active interval.
func (r *Recorder) Record(v int64) {
	r.inFlight.Add(1)
	r.active.Load().Record(v)
	r.inFlight.Add(-1)
}

// Rotate starts a fresh interval, merges the previous one into the window, and returns it.
func (r *Recorder) Rotate() *Histogram {
	fresh := New(r.lowest, r.highest, r.sigFigs)
	old := r.active.Swap(fresh)
	// A Record increments inFlight before it loads the pointer, so this wait
	// covers a record that already chose old and has not written it yet.
	for r.inFlight.Load() != 0 {
		runtime.Gosched()
	}
	r.mu.Lock()
	r.window.Merge(old)
	r.mu.Unlock()
	return old
}

// Window is the cumulative histogram of rotated intervals.
func (r *Recorder) Window() *Histogram {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.window
}

// ResetWindow clears the cumulative histogram. The active interval is kept.
func (r *Recorder) ResetWindow() {
	r.mu.Lock()
	r.window.Reset()
	r.mu.Unlock()
}
