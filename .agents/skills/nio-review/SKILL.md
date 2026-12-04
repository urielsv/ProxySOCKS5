---
name: nio-review
description: Review C changes for non-blocking I/O correctness, the pass/fail grading condition of this project. Use before opening a PR that touches sockets, the selector, buffers, parsers or session state machines, or when asked to check blocking calls, partial reads/writes or descriptor leaks.
---

# Non-blocking I/O review

The assignment fails outright if any read, write, accept or connect blocks, or if partial reads and writes are mishandled (`C-005`, `NFR-007`, `BR-007`). This review hunts exactly those defects in a diff. Other quality concerns belong to `/code-review`.

## Steps

1. **Fix the scope.** Diff against the merge-base with `main` (`git diff $(git merge-base HEAD origin/main)...HEAD -- '*.c' '*.h'`), excluding `reference/`. Done when you have the list of changed C functions.
2. **Trace each changed function to the event loop.** For every function, find the selector callback (`handle_read`, `handle_write`, `handle_block`, `handle_close`) or state-machine state that reaches it. Done when every changed function is either reached from the loop or proven to run only at startup, shutdown, or on a resolver worker.
3. **Apply every rule below to every function on the loop path.** Read the code; do not rely on names or comments.
4. **Report.** One finding per violation: `file:line`, rule, what happens at runtime (which peer stalls, what leaks, what is lost), and the fix. Order by severity: blocking call or lost data first, leaks second, robustness third. If there are no findings, list the functions you checked, so the reader can see the review's coverage.

## Rules

**Blocking calls.** On the loop path, only these may touch a descriptor: `read`/`recv`/`write`/`send`/`accept`/`connect` on a descriptor set `O_NONBLOCK`, and `close`. Flag any `getaddrinfo`/`gethostbyname` (must go to the resolver pool, ADR-0004), `sleep`/`usleep`/`nanosleep`, `fprintf`/`fputs`/`fflush` to the access log (must go through the ring buffer, ADR-0010), `fopen`/`fread`/`fwrite`, `system`/`popen`, lock waits on mutexes shared with resolver workers held across I/O, and loops that retry I/O until it completes.

**Non-blocking setup.** Every socket created or accepted is set `O_NONBLOCK` before its first I/O and before `connect`. `connect` returning `-1` with `EINPROGRESS` registers for write interest; completion is read with `getsockopt(SO_ERROR)`, not assumed.

**Partial reads.** A read may return any count from 1 to the requested size. Parsers consume what arrived and keep their state for the next byte; nothing assumes a whole message per read. `0` means the peer closed its write side.

**Partial writes.** A write may send fewer bytes than asked. The unsent rest stays in the buffer and write interest stays on until it drains. Data is never discarded or rewritten.

**Expected errno values.** `EAGAIN`/`EWOULDBLOCK` mean "wait for the next event", never an error or a busy retry. `EINTR` is retried or waited on. `ECONNRESET`/`EPIPE` end the session cleanly. `SIGPIPE` cannot kill the process (`MSG_NOSIGNAL` or `SO_NOSIGPIPE`).

**Interest management.** Read interest is dropped when the outgoing buffer for the other side is full (backpressure) and restored when space frees up. Write interest is on only while there is data to send, otherwise the loop spins. No descriptor stays registered with empty interest and no timeout.

**Buffers.** Every buffer is bounded; writes into it check space first; reads into it pass the free size, never a constant. No allocation grows with peer input.

**Resource lifetime.** Every descriptor and allocation is released exactly once on every path: normal close, error, timeout, client disconnect during name resolution (the job's cancellation flag is set), and shutdown. A closed descriptor is unregistered from the selector before or as it is closed.

**Timeouts.** Every state that waits on a peer has a timeout from the settings (NFR-008); a silent peer cannot hold a session forever.

**Fairness.** A single callback does bounded work: it reads at most one buffer's worth, then returns to the loop, so one fast peer cannot starve the others (NFR-006).
