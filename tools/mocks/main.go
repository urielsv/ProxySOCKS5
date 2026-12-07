// Command mocks serves echo, sink, source, slow and reset TCP listeners
// and a one-shot stats port. It is a development tool and is not part of
// the graded proxy.
package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"

	"github.com/urielsv/ProxySOCKS5/tools/internal/mocksrv"
)

func main() {
	cfg, err := parseArgs(os.Args[1:])
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(2)
	}
	running, err := mocksrv.Start(cfg)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	<-sig
	running.Close()
}

func parseArgs(args []string) (mocksrv.Config, error) {
	fs := flag.NewFlagSet("mocks", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	echo := fs.String("echo", "", "comma-separated echo listen addresses")
	sink := fs.String("sink", "", "comma-separated sink listen addresses")
	source := fs.String("source", "", "comma-separated source listen addresses")
	slow := fs.String("slow", "", "comma-separated slow listen addresses")
	reset := fs.String("reset", "", "comma-separated reset listen addresses")
	stats := fs.String("stats", "", "stats listen address")
	buf := fs.Int("buf", 16384, "bytes per connection")
	slowDelay := fs.Duration("slow-delay", 2*time.Second, "delay before a slow listener echoes")
	slowRate := fs.Int("slow-rate", 1024, "slow echo bytes per second; 0 never reads")
	resetBytes := fs.Int("reset-after-bytes", 0, "RST after this many bytes read; 0 disables the byte trigger")
	resetAfter := fs.Duration("reset-after", 0, "RST after this delay; 0 disables the timer")
	sourceRate := fs.Int("source-rate", 0, "source bytes per second; 0 is as fast as the peer reads")
	if err := fs.Parse(args); err != nil {
		return mocksrv.Config{}, err
	}
	cfg := mocksrv.Config{
		Echo:            splitAddrs(*echo),
		Sink:            splitAddrs(*sink),
		Source:          splitAddrs(*source),
		Slow:            splitAddrs(*slow),
		Reset:           splitAddrs(*reset),
		Stats:           *stats,
		Buf:             *buf,
		SlowDelay:       *slowDelay,
		SlowRate:        *slowRate,
		ResetAfterBytes: *resetBytes,
		ResetAfter:      *resetAfter,
		SourceRate:      *sourceRate,
	}
	if len(cfg.Echo)+len(cfg.Sink)+len(cfg.Source)+len(cfg.Slow)+len(cfg.Reset) == 0 && cfg.Stats == "" {
		return mocksrv.Config{}, errors.New("give at least one listen address")
	}
	if cfg.Buf < 1 {
		return mocksrv.Config{}, errors.New("buf must be positive")
	}
	if *slowRate < 0 || *sourceRate < 0 || *resetBytes < 0 {
		return mocksrv.Config{}, errors.New("rates and reset-after-bytes must be >= 0")
	}
	return cfg, nil
}

func splitAddrs(s string) []string {
	if s == "" {
		return nil
	}
	parts := strings.Split(s, ",")
	out := make([]string, 0, len(parts))
	for _, p := range parts {
		p = strings.TrimSpace(p)
		if p != "" {
			out = append(out, p)
		}
	}
	return out
}
