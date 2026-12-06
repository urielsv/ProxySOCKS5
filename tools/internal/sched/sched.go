// Package sched is the open-model clock: event k is due at start + phase + k·interval,
// whether or not earlier events have finished.
package sched

import (
	"context"
	"time"
)

// Schedule is the timetable for one session's events.
type Schedule struct {
	Start    time.Time
	Phase    time.Duration
	Interval time.Duration
}

// At is when event k should happen.
func (s Schedule) At(k int64) time.Time {
	return s.Start.Add(s.Phase + time.Duration(k)*s.Interval)
}

// SleepUntil waits until t. The lag is how late the wait ended (never negative).
// The bool is false when ctx ends first; the lag is then zero.
func SleepUntil(ctx context.Context, t time.Time) (time.Duration, bool) {
	now := time.Now()
	if !now.Before(t) {
		return now.Sub(t), true
	}
	timer := time.NewTimer(time.Until(t))
	defer timer.Stop()
	select {
	case <-ctx.Done():
		return 0, false
	case <-timer.C:
		lag := time.Since(t)
		if lag < 0 {
			lag = 0
		}
		return lag, true
	}
}
