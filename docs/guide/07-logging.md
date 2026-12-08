# 7. Logging

## The problem

Both programs log operational events to stderr with levels `error`, `warn`, `info` and `debug` (NFR-021). That sounds like `fprintf(stderr, ...)`, and before the loop starts it is fine. While the loop runs it is not: stderr is often a pipe (`socks5d 2>&1 | tee run.log`, a service manager's journal, an SSH session the operator suspended). When the reader stops, the pipe fills, and a blocking `write` to stderr stops the loop thread, and with it every **session**. The audit found exactly that: in-loop `fprintf` in the course selector. It violates C-005 as surely as a blocking `recv`.

The log must also never become an attack channel. Peers control some of the text that reaches it (usernames, host names), and the log must never contain secrets (NFR-011, NFR-013).

## How it works

`src/common/log.{c,h}` has two modes; `src/core/logsink.{c,h}` connects the second one to the selector (spec 0002 tasks T5 and T11).

### Formatting, in both modes

```text
2026-12-04T15:02:11.042Z socks5d warn: <message>
```

`log_emit` formats into a stack buffer of `LOG_LINE_MAX` (512) bytes with `vsnprintf`, replaces bytes below `0x20` and `0x7F` with `?`, and truncates with `...` (criterion 25). A username containing `\n` therefore cannot forge a second line, and an ESC cannot drive the operator's terminal. No log call takes a password argument; callers log usernames and addresses only (NFR-011, checked in review). `log_emit` saves and restores `errno`, so logging inside an error path does not change the error being handled.

### Direct mode: before and after the loop

Each line goes out with one `write` to the configured descriptor, retried only on `EINTR` (criterion 28). If the write is short or fails, the rest of the line is dropped. Blocking is acceptable here because no session exists yet, or none any more.

### Ring mode: while the loop runs

![Operational log ring and its drain](../diagrams/log-ring.svg)

`logsink_attach(selector, STDERR_FILENO)` puts the log in ring mode:

1. It saves stderr's file status flags and sets `O_NONBLOCK`.
2. It registers stderr with the selector with `OP_NOOP`, so the registration costs nothing while there is nothing to write.
3. It calls `log_attach(notify_writable, sink)`.

From then on, `log_emit` never calls `write` (criterion 26). It appends the whole line to a 16 KiB ring, or drops it:

```c
/* src/common/log.c, condensed */
static void enqueue_line(const char *line, size_t length) {
    const size_t available = sizeof logger.ring - logger.used;
    if (length > available) {
        logger.dropped++;                    /* never half a line */
        return;
    }
    const bool was_empty = logger.used == 0;
    /* first, if lines were dropped and there is room: "... warn: <n> log lines dropped" */
    append_line(line, length);               /* may wrap: two memcpy calls */
    if (was_empty && logger.notify != NULL) {
        logger.notify(logger.notify_context);
    }
}
```

The first line into an empty ring calls the notify callback, which sets `OP_WRITE` on the sink registration through `selector_set_interest_key`. The new interest takes effect at the next `poll`, so a line logged from inside a handler never writes during that handler. When stderr polls writable, the sink's `handle_write` calls `log_drain`:

```c
enum log_drain_status log_drain(void) {
    size_t count = sizeof logger.ring - logger.tail;     /* contiguous span from the tail */
    if (count > logger.used) count = logger.used;
    if (count > PIPE_BUF) count = PIPE_BUF;
    const ssize_t written = write(logger.fd, logger.ring + logger.tail, count);
    if (written > 0) { advance tail; return log_pending() ? LOG_DRAIN_MORE : LOG_DRAIN_EMPTY; }
    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return LOG_DRAIN_MORE;
    logger.failed = true;
    return LOG_DRAIN_ERROR;
}
```

- **At most `PIPE_BUF` bytes per call** (criterion 27). A write of up to `PIPE_BUF` bytes to a pipe is atomic, and on Linux and macOS a pipe polls writable only when at least that much room is free, so a writable pipe takes the whole chunk in one call. It also bounds the work per callback (NFR-006).
- **A short write keeps the rest.** The tail moves by what the kernel took; the next `POLLOUT` continues. The bytes on stderr are always whole lines in order.
- **Empty → `OP_NOOP`.** When the drain reports `LOG_DRAIN_EMPTY` the sink drops back to `OP_NOOP` (criterion 59).
- **Error → detach.** On `LOG_DRAIN_ERROR` (`EPIPE`, `EBADF`) the sink unregisters; its `handle_close` calls `log_detach` and restores stderr's original flags. Later lines fall back to direct mode, where a failing `write` is ignored.

### Detaching

`log_detach` leaves ring mode. It does one of two things, and never leaves half a line on the descriptor:

- **Flush**, on a normal shutdown: the loop has stopped, so blocking is allowed again, and the remaining lines are written out completely.
- **Discard**, when the descriptor has failed (a write error, an invalid fd on the `POLLNVAL` path): the ring is dropped.

This is the intended behaviour; the fix that makes the flush complete and line-safe is being applied to `feat/selector-log-sink` (the current code stops the flush at the first `EAGAIN`).

Shutdown order in `socks5d` (spec 0003): stop accepting and end sessions, drain the **access log**, then `logsink_detach`, `resolver_destroy`, `selector_destroy`.

## Why this design

The operational log reuses the pattern ADR-0010 chose for the **access log**: format into a bounded in-memory ring, drain through the selector when the descriptor is writable, one bounded chunk at a time. The 0002 design applies it to stderr without a new ADR, because it is the same decision applied to a second sink.

| Option | Why not |
|---|---|
| `fprintf(stderr)` / direct `write` from the loop | Blocks the loop when the reader stalls (C-005). The 0002 design says that choosing it would need an ADR accepting the blocking risk. |
| `syslog()` | May block on its socket, and is configured outside the project (ADR-0010). |
| A dedicated logging thread | Avoids blocking, but adds a second kind of thread and shared state beyond the resolver pool (NFR-001, ADR-0010). |
| Grow the ring when full | Unbounded memory under a log flood, against NFR-003's spirit; dropping with a count tells the operator what happened. |
| **Ring of whole lines, drained by the selector (chosen)** | The loop never waits on stderr, memory is fixed, and lines stay intact. |

## Pitfalls

- **Logging from a resolver worker.** `log_emit` is loop-thread only; the ring has no lock. Workers report through job results (chapter 6).
- **Forgetting to restore stderr's flags.** `O_NONBLOCK` is a property of the *open file description*, shared with the shell and any other process that inherited the same stderr. Leaving it set can make the parent shell's next write fail with `EAGAIN`. `logsink` restores the saved flags in `handle_close`.
- **stderr as a regular file.** A regular file always polls writable and ignores `O_NONBLOCK`, so a drain can still wait on the disk. Writes are small and land in the page cache, so the wait is short; for a strict guarantee point stderr at a pipe (ADR-0010 names the same limit for the access log).
- **Expecting every line.** Under a flood the ring drops new lines and reports `<n> log lines dropped` before the next line that fits. Note the difference from ADR-0010, whose access-log ring drops the *oldest* undrained records; the operational log keeps what it already has.
- **Secrets.** Never pass a password, even truncated or masked, to `log_emit`.

## Try it

- `tests/common/log_test.c`, `direct_output_filters_levels_and_sanitizes_and_truncates_lines` and `level_names_are_exact`.
- `tests/core/logsink_test.c`, `handler_output_waits_for_the_next_poll_and_the_sink_detaches_on_error`: a line logged inside a handler is written only after the next `poll`, and a closed reader detaches the sink.
- `full_pipe_and_full_ring_keep_whole_lines_and_report_drops`: fills a non-blocking pipe and the ring, then checks that only whole lines come out and the drop count appears.

Next: [8. Life of a request](08-life-of-a-request.md).
