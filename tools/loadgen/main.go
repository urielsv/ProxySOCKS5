// Command loadgen is the stress client. probe runs one handshake.
// run and env arrive with the later tasks. Credentials come from the environment.
package main

import (
	"fmt"
	"io"
	"os"
)

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr, os.Getenv))
}

func run(args []string, stdout, stderr io.Writer, getenv func(string) string) int {
	if len(args) == 0 || args[0] == "-h" || args[0] == "-help" || args[0] == "--help" {
		fmt.Fprintln(stderr, usage)
		return 3
	}
	switch args[0] {
	case "probe":
		return probe(args[1:], stdout, stderr, getenv)
	default:
		fmt.Fprintf(stderr, "unknown command %q\n%s\n", args[0], usage)
		return 3
	}
}

const usage = `usage:
  loadgen probe -proxy HOST:PORT -dest HOST:PORT [-atyp 1|3|4] [-expect 0x00] [-timeout 15s]

SOCKS credentials are LOADGEN_USER and LOADGEN_PASS.`
