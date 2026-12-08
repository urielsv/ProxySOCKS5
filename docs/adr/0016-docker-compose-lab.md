# Build profiles and a Docker Compose lab for live debugging and profiling

The Makefile offers five build profiles, and `docker compose` runs a lab: the proxy next to everything needed to exercise and watch it live (NFR-022).

| Profile | Flags | Purpose |
|---|---|---|
| `make release` | `-O2 -DNDEBUG` | Shipping and benchmarks |
| `make debug` | `-O0 -g3` | gdb / lldb |
| `make asan` | `-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer` | Memory errors and undefined behaviour |
| `make tsan` | `-O1 -g -fsanitize=thread` | The resolver pool (ADR-0004) |
| `make profile` | `-O2 -g -fno-omit-frame-pointer -DNDEBUG` | perf, flamegraphs, Instruments |

Release and profile define `NDEBUG`, so profiling measures the shipped binary: asserts guard only preconditions no input can reach (0002 design, error handling), the release-profile buffer test proves the `size_t` bounds checks hold without asserts (0002 criterion 6), and `parser_definition_valid` stays a debug-only assertion.

The lab (`make lab PROFILE=asan`, `make lab-down`, `make lab-tmux`) starts these services on one network:

- the proxy in the chosen profile, optionally under `gdbserver` or valgrind;
- mock destinations: echo, sink, slow responder, connection resetter;
- a mock DNS server resolving one name to several addresses, some dead (FR-006);
- the Go load generator, with adjustable rate and session count;
- a monitor running the management client in watch mode (FR-054);
- a live tail of the access log.

`make lab-tmux` opens one tmux pane per service. Profiling scripts live in `tools/profile/` (`perf record` + flamegraph, valgrind massif and callgrind, heaptrack), and stress runs write their results to `docs/report/stress/` (NFR-005).

Docker gives macOS developers the reference Linux environment (ADR-0011), including perf and valgrind, which do not run on Apple Silicon, and lets every member reproduce the same scenario with one command.

## Considered options

- **Scripts that start processes on the host.** No Docker needed, but behaviour differs between Linux and macOS and the mocks need host ports and DNS overrides.
- **Vagrant or full VMs.** Heavier and slower to start for the same result.

## Consequences

- Docker is a development dependency only; the graded build needs nothing but `make` and a C compiler.
- perf inside a container needs `--cap-add SYS_ADMIN` (or `--privileged`); the lab's profile service sets it, and only that service.
