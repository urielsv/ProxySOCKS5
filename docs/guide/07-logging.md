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
/* src/common/log.c */
static void enqueue_line(const char *line, size_t length) {
    const size_t available = sizeof logger.ring - logger.used;
    if (length > available) {
        count_drop();
        return;
    }
    const bool was_empty = logger.used == 0;
    if (logger.dropped != 0) {
        char notice[LOG_LINE_MAX + 1];
        const size_t notice_len =
            format_drop_notice(notice, "%zu log lines dropped", logger.dropped);
        /* The line goes in only with its drop report, so no gap passes unreported. */
        if (notice_len > available - length) {
            count_drop();
            return;
        }
        if (notice_len != 0) {
            append_line(notice, notice_len);
            logger.dropped = 0;
        }
    }
    append_line(line, length);
    if (was_empty && logger.notify != NULL) {
        logger.notify(logger.notify_context);
    }
}
```

A line that does not fit is dropped whole and counted (`count_drop` saturates at `SIZE_MAX`). While the count is non-zero, the drop notice rides with the next line that fits: a `warn: <n> log lines dropped` line goes into the ring immediately before it, and the count resets. A line that would fit alone but not together with its notice is dropped and counted too, so a gap in the output is always reported where it happened. `append_line` may wrap around the end of the ring, which takes two `memcpy` calls.

The first line into an empty ring calls the notify callback, which sets `OP_WRITE` on the sink registration through `selector_set_interest_key`. The new interest takes effect at the next `poll`, so a line logged from inside a handler never writes during that handler. When stderr polls writable, the sink's `handle_write` calls `log_drain`:

```c
/* src/common/log.c, condensed */
enum log_drain_status log_drain(void) {
    if (!log_pending()) {
        return LOG_DRAIN_EMPTY;
    }
    if (logger.failed) {
        return LOG_DRAIN_ERROR;
    }
    size_t count = sizeof logger.ring - logger.tail;
    if (count > logger.used) {
        count = logger.used;
    }
    if (count > PIPE_BUF) {
        count = PIPE_BUF;
    }

    const ssize_t written = write(logger.fd, logger.ring + logger.tail, count);
    if (written > 0) {
        ...                                              /* advance the tail by written */
        return log_pending() ? LOG_DRAIN_MORE : LOG_DRAIN_EMPTY;
    }
    if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
        return LOG_DRAIN_MORE;
    }
    logger.failed = true;
    return LOG_DRAIN_ERROR;
}
```

`count` starts as the contiguous span from the tail to the end of the ring.

- **At most `PIPE_BUF` bytes per call** (criterion 27). A write of up to `PIPE_BUF` bytes to a pipe is atomic, and on Linux and macOS a pipe polls writable only when at least that much room is free, so a writable pipe takes the whole chunk in one call. It also bounds the work per callback (NFR-006).
- **A short write keeps the rest.** The tail moves by what the kernel took; the next `POLLOUT` continues. The bytes on stderr are always whole lines in order.
- **Empty → `OP_NOOP`.** When the drain reports `LOG_DRAIN_EMPTY` the sink drops back to `OP_NOOP` (criterion 59).
- **Error → discard.** Once a write fails with anything else (`EPIPE`, `EBADF`), `failed` sticks and every later drain reports `LOG_DRAIN_ERROR` until the ring is discarded. The sink then unregisters, and its `handle_close` calls `log_detach(LOG_DETACH_DISCARD)` (next section). Later lines fall back to direct mode, where a failing `write` is ignored.

### Detaching

`log_detach(mode)` leaves ring mode and resets the ring, the drop count and the notify callback. `logsink` picks the mode from how its registration ends, and records that reason before it unregisters:

```c
/* src/core/logsink.c */
/* SINK_LOST covers POLLNVAL and selector_destroy, which reach here without drop_registration.
 * Those paths leave the descriptor alone: its number may already name another file, and it
 * stays non-blocking so later direct writes from inside the loop cannot block it. */
static void handle_close(struct selector_key *key) {
    struct sink *sink = key->data;
    if (sink->end != SINK_DETACHED) {
        log_detach(LOG_DETACH_DISCARD);
    }
    free(sink);
}
```

- **`LOG_DETACH_FLUSH`, on `logsink_detach`.** The normal shutdown path, called after the loop has stopped. `logsink_detach` first restores the descriptor's saved file status flags when they did not include `O_NONBLOCK`, so the flush that follows blocks instead of stopping at `EAGAIN`. `log_detach(LOG_DETACH_FLUSH)` then writes the whole ring with blocking writes, continuing after partial writes and `EINTR`, and finally writes the `<n> log lines dropped` notice directly if lines were dropped since the last report. If the descriptor had already failed, or a flush write fails, the rest of the ring and the count are discarded. Only then does `logsink_detach` unregister the sink, marked `SINK_DETACHED` so `handle_close` does not discard again.
- **`LOG_DETACH_DISCARD`, on every other path:** a drain error, a failed interest change (`selector_set_interest_key` from the notify callback or from `handle_write`), `POLLNVAL`, or `selector_destroy` with the sink still registered. The ring is dropped without writing, and the descriptor is not touched: no `fcntl`, because the number may already name another file, and keeping `O_NONBLOCK` stops later direct writes from blocking the loop.

```c
/* src/core/logsink.c */
void logsink_detach(fd_selector s) {
    struct sink *sink = log_attachment(notify_writable);
    if (sink == NULL || s != sink->key.s) {
        return;
    }
    /* O_NONBLOCK lives on the open file description shared with the shell, so restore it first;
     * the flush then blocks instead of losing the tail on EAGAIN. */
    if (!(sink->original_flags & O_NONBLOCK)) {
        (void)fcntl(sink->key.fd, F_SETFL, sink->original_flags);
    }
    log_detach(LOG_DETACH_FLUSH);
    drop_registration(sink, SINK_DETACHED);
}
```

Either way the descriptor never receives half a line.

Shutdown order in `socks5d` (spec 0003): stop accepting and end sessions, drain the **access log** for up to 2 s, `accesslog_detach`, then `logsink_detach`, `resolver_destroy`, `selector_destroy`.

## Why this design

The operational log reuses the pattern ADR-0010 chose for the **access log**: format into a bounded in-memory ring, drain through the selector when the descriptor is writable, one bounded chunk at a time. The 0002 design applies it to stderr without a new ADR, because it is the same decision applied to a second sink.

| Option | Why not |
|---|---|
| `fprintf(stderr)` / direct `write` from the loop | Blocks the loop when the reader stalls (C-005). The 0002 design says that choosing it would need an ADR accepting the blocking risk. |
| `syslog()` | May block on its socket, and is configured outside the project (ADR-0010). |
| A dedicated logging thread | Avoids blocking, but adds a second kind of thread and shared state beyond the resolver pool (NFR-001, ADR-0010). |
| Grow the ring when full | Unbounded memory under a log flood, against NFR-003's spirit; dropping with a count tells the operator what happened. Whether to drop the newest lines (the code) or the oldest (ADR-0010's access-log wording) is open in [issue #108](https://github.com/urielsv/ProxySOCKS5/issues/108). |
| **Ring of whole lines, drained by the selector (chosen)** | The loop never waits on stderr, memory is fixed, and lines stay intact. |

## Pitfalls

- **Logging from a resolver worker.** `log_emit` is loop-thread only; the ring has no lock. Workers report through job results (chapter 6).
- **Forgetting to restore stderr's flags.** `O_NONBLOCK` is a property of the *open file description*, shared with the shell and any other process that inherited the same stderr. Leaving it set can make the parent shell's next write fail with `EAGAIN`. `logsink_detach` restores the saved flags before it flushes; that is why a program must call it on every normal exit path. The discard paths deliberately leave the flags alone.
- **stderr as a regular file.** A regular file always polls writable and ignores `O_NONBLOCK`, so a drain can still wait on the disk. Writes are small and land in the page cache, so the wait is short; for a strict guarantee point stderr at a pipe (ADR-0010 names the same limit for the access log).
- **Expecting every line.** Under a flood the ring drops *new* lines and keeps what it already holds; the `<n> log lines dropped` notice rides with the next line that fits. ADR-0010 says the access-log ring drops the *oldest* undrained records instead. Which policy both rings should follow is an open question, tracked in [issue #108](https://github.com/urielsv/ProxySOCKS5/issues/108); until it is settled, the operational log drops the newest lines.
- **Secrets.** Never pass a password, even truncated or masked, to `log_emit`.

## Try it

- `tests/common/log_test.c`, `direct_output_filters_levels_and_sanitizes_and_truncates_lines` and `level_names_are_exact`.
- `tests/core/logsink_test.c`, `handler_output_waits_for_the_next_poll_and_the_sink_detaches_on_error`: a line logged inside a handler is written only after the next `poll`, and a closed reader detaches the sink.
- `full_pipe_and_full_ring_keep_whole_lines_and_report_drops`: fills a non-blocking pipe and the ring, then checks that only whole lines come out and that `warn: 8 log lines dropped` arrives with the next line.
- `normal_detach_restores_blocking_and_flushes_the_whole_ring_through_a_signal`: `logsink_detach` onto a full pipe with a slow reader, interrupted by `SIGALRM`, restores blocking mode and delivers every line plus the drop notice.
- `normal_detach_after_the_reader_closed_discards_and_restores_blocking` and `an_invalid_descriptor_discards_the_ring_and_leaves_ring_mode` (the `POLLNVAL` path).
- `tests/common/log_test.c`, `a_line_that_fits_only_without_the_drop_report_is_dropped_too`, `odd_lines_wrapping_the_ring_arrive_whole_and_in_order` and `drain_reports_a_closed_reader_until_the_ring_is_discarded`.

Next: [8. Life of a request](08-life-of-a-request.md).
