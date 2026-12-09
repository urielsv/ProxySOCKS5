package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"os"
	"strings"

	"github.com/urielsv/ProxySOCKS5/tools/internal/hostinfo"
)

func envMode(ctx context.Context, args []string, stderr io.Writer, getenv func(string) string) int {
	fs := flag.NewFlagSet("env", flag.ContinueOnError)
	fs.SetOutput(stderr)
	var opts hostinfo.EnvOptions
	out := fs.String("out", "env.json", "environment capture output file")
	fs.IntVar(&opts.ProxyPID, "proxy-pid", 0, "proxy process ID")
	fs.IntVar(&opts.GenPID, "gen-pid", 0, "generator process ID (defaults to this process)")
	fs.IntVar(&opts.MockPID, "mock-pid", 0, "mock process ID")
	fs.StringVar(&opts.Settings, "settings", "", "file containing socks5ctl SETTINGS output")
	fs.StringVar(&opts.Profile, "profile", "", "build profile used for the proxy")
	fs.StringVar(&opts.Topology, "topology", "", "runner topology")
	overrides := fs.String("override", "", "comma-separated preflight overrides")
	if err := fs.Parse(args); err != nil {
		return 3
	}
	if fs.NArg() != 0 || *out == "" || opts.ProxyPID < 0 || opts.GenPID < 0 || opts.MockPID < 0 {
		fmt.Fprintln(stderr, "env requires an output path and nonnegative process IDs")
		return 3
	}
	for _, item := range strings.Split(*overrides, ",") {
		if item = strings.TrimSpace(item); item != "" {
			opts.Overrides = append(opts.Overrides, item)
		}
	}
	opts.Compiler = getenv("CC")
	env, err := hostinfo.CaptureEnv(ctx, opts)
	if err == nil {
		var data []byte
		data, err = json.MarshalIndent(env, "", "  ")
		if err == nil {
			err = os.WriteFile(*out, append(data, '\n'), 0o644)
		}
	}
	if err != nil {
		fmt.Fprintf(stderr, "env: %v\n", err)
		return 3
	}
	return 0
}
