package sched

import (
	"context"
	"testing"
	"time"
)

func TestAtIsLinear(t *testing.T) {
	start := time.Unix(1_800_000_000, 0)
	s := Schedule{Start: start, Phase: 25 * time.Millisecond, Interval: 100 * time.Millisecond}
	if got := s.At(0); !got.Equal(start.Add(25 * time.Millisecond)) {
		t.Fatalf("k0 = %s", got)
	}
	if got := s.At(4); !got.Equal(start.Add(425 * time.Millisecond)) {
		t.Fatalf("k4 = %s", got)
	}
	// k and k+1 differ by exactly one interval, for a large k.
	if s.At(1_000_000).Sub(s.At(999_999)) != s.Interval {
		t.Fatal("interval not constant")
	}
}

func TestSleepUntilLagNonNegative(t *testing.T) {
	lag, ok := SleepUntil(context.Background(), time.Now().Add(20*time.Millisecond))
	if !ok {
		t.Fatal("cancelled")
	}
	if lag < 0 {
		t.Fatalf("lag %s", lag)
	}
	if lag > 200*time.Millisecond {
		t.Fatalf("lag %s too large", lag)
	}
	late, ok := SleepUntil(context.Background(), time.Now().Add(-5*time.Millisecond))
	if !ok || late < 5*time.Millisecond {
		t.Fatalf("past lag %s ok %v", late, ok)
	}
}

func TestSleepUntilCancelled(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if _, ok := SleepUntil(ctx, time.Now().Add(time.Hour)); ok {
		t.Fatal("cancelled context still waited")
	}
	ctx, cancel = context.WithCancel(context.Background())
	go func() {
		time.Sleep(10 * time.Millisecond)
		cancel()
	}()
	start := time.Now()
	if _, ok := SleepUntil(ctx, time.Now().Add(time.Hour)); ok {
		t.Fatal("waited the full hour")
	}
	if time.Since(start) > time.Second {
		t.Fatal("cancellation was late")
	}
}
