# The selector multiplexes with poll(), not select() or epoll/kqueue

The selector keeps the course material's API (register a descriptor with an `fd_handler` and an interest set, then run the loop) but its backend is `poll()` over a growable `pollfd` array. Name-resolution completions wake it through a self-pipe instead of a signal.

The required 500 sessions need about 1010 descriptors (two per session, plus listening sockets, management sessions, the log and the wake-up pipe). `select()` cannot hold them safely, and `poll()` is the simplest POSIX backend that can.

## Considered options

- **`select`/`pselect` (the course material).** An `fd_set` is a fixed bitmap of `FD_SETSIZE` bits (1024 on Linux and macOS). `FD_SET` on a descriptor ≥ 1024 is undefined behaviour: it silently writes past the bitmap. The design would top out near 510 sessions, so the stress test's "maximum simultaneous sessions" would measure the bitmap, not our server. Each iteration also rebuilds the sets and the kernel scans every descriptor up to the highest one.
- **`poll()` (chosen).** POSIX.1-2008, identical on Linux and macOS (NFR-019, NFR-023). No limit on descriptor values; the count is bounded only by `RLIMIT_NOFILE`. Cost is O(n) per call, which is microseconds for n in the low thousands, so it is not the bottleneck at our scale.
- **epoll (Linux) + kqueue (macOS).** O(active descriptors) per wake-up and the right tool for tens of thousands of connections. It means two non-POSIX backends to write, test and debug, and its advantage only appears far beyond the required load.

## Consequences

- The self-pipe removes the signal-based wake-up and its races (`SIGALRM` interrupting arbitrary syscalls).
- If stress results show `poll()` dominating CPU, an epoll/kqueue backend can be added behind the same API; it is listed in `docs/extensions.md`.
- Startup raises the soft `RLIMIT_NOFILE` to cover the max-clients setting (NFR-009).
