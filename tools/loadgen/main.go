// Command loadgen is the stress client. probe runs one handshake and run
// holds sessions. Credentials come from the environment.
package main

import (
	"context"
	"fmt"
	"io"
	"os"
	"os/signal"
	"syscall"
)

func main() {
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	os.Exit(runWith(ctx, os.Args[1:], os.Stdout, os.Stderr, os.Getenv))
}

func run(args []string, stdout, stderr io.Writer, getenv func(string) string) int {
	return runWith(context.Background(), args, stdout, stderr, getenv)
}

func runWith(ctx context.Context, args []string, stdout, stderr io.Writer, getenv func(string) string) int {
	if len(args) == 0 || args[0] == "-h" || args[0] == "-help" || args[0] == "--help" {
		fmt.Fprintln(stderr, usage)
		return 3
	}
	switch args[0] {
	case "env":
		return envMode(ctx, args[1:], stderr, getenv)
	case "probe":
		return probe(args[1:], stdout, stderr, getenv)
	case "run":
		return runMode(ctx, args[1:], stdout, stderr, getenv)
	default:
		fmt.Fprintf(stderr, "unknown command %q\n%s\n", args[0], usage)
		return 3
	}
}

const usage = `usage:
  loadgen probe -proxy HOST:PORT -dest HOST:PORT [-atyp 1|3|4] [-expect 0x00] [-timeout 15s]
  loadgen run -mode hold|bulk-down|bulk-up|rr|churn -proxy HOST:PORT | -direct -dest HOST:PORT -out DIR
              [-target N] [-step N] [-open-rate R] [-step-hold 30s] [-continue]
              [-expect-cap N] [-payload 64] [-interval 10s] [-duration 0s|inf]
              [-test NAME] [-variant NAME] [-reps N] [-reference FILE]
              [-proxy-pid PID] [-mock-stats HOST:PORT[,HOST:PORT...]]
              [-core-max 80] [-ref-ratio 1.5]
              [-handshake-p99 1s] [-echo-p99 100ms] [-lag-p99 10ms]
              bulk: -sessions N[,N...] -probe HOST:PORT -open-rate R [-warmup 10s] [-sustain 60s] [-verify]
              rr: -sessions N[,N...] -size S -rate-per-session R -open-rate R [-sustain 60s]
              churn: -rates R[,R...] [-per-rate 10s]
  loadgen env [-out FILE] [-proxy-pid PID] [-gen-pid PID] [-mock-pid PID]
              [-settings FILE] [-profile NAME] [-topology NAME] [-override LIST]

SOCKS credentials are LOADGEN_USER and LOADGEN_PASS.`
