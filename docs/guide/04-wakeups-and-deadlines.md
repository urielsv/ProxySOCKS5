# 4. Wake-ups and deadlines

The selector sleeps in `poll` until a descriptor is ready. Two other things must also end that sleep: an event from outside the loop (a resolver worker finished, `SIGTERM` arrived), and the passage of time (a peer has been silent too long). This chapter covers both. They live in `src/core/selector.c` (spec 0002 tasks T7 and T8).

## Part 1: the self-pipe

### The problem

A resolver worker thread that finishes a lookup must tell the loop thread, which is asleep in `poll` with no descriptor of its own to wake on. A signal handler for `SIGINT`/`SIGTERM` has the same problem (FR-012). And whatever the producer does must be safe from a signal handler and from another thread, where almost nothing is.

### How it works

`selector_new` creates a pipe, makes both ends `O_NONBLOCK` and `FD_CLOEXEC`, and registers the read end with an internal handler. Waking the loop is writing one byte:

```c
/* src/core/selector.c */
void selector_wake(fd_selector s) {
    if (s == NULL) return;
    const int saved_errno = errno;
    const char byte = 0;
    ssize_t written;
    do {
        written = write(s->wake_w, &byte, 1);
    } while (written < 0 && errno == EINTR);
    /* EAGAIN means a wake is already pending. */
    errno = saved_errno;
}
```

The read end becomes readable, `poll` returns, and the internal handler drains the pipe and calls the one wake handler registered with `selector_set_wake_handler`:

```c
static void drain_wake(struct selector_key *key) {
    fd_selector s = key->s;
    char bytes[1024];
    size_t remaining = 65536;
    /* Bound each dispatch even if workers keep writing while the pipe drains. */
    while (remaining != 0) {
        const ssize_t count = read(key->fd, bytes, sizeof bytes);
        ...                                  /* EINTR: retry; EAGAIN: empty; other: log at warn */
    }
    if (s->wake_handler != NULL) s->wake_handler(s->wake_context);
}
```

![Waking the selector through the self-pipe](../diagrams/self-pipe-wake.svg)

Properties that matter:

- **Async-signal-safe.** `write` is on the POSIX list of async-signal-safe functions; `pthread_mutex_lock`, `malloc` and `fprintf` are not. `selector_wake` uses nothing else, and it saves and restores `errno` because the interrupted code may be about to read it.
- **Thread-safe.** A one-byte `write` to a pipe is atomic. `selector_wake` is the only selector function that may be called off the loop thread (criterion 41).
- **Never blocks.** The write end is non-blocking. If the pipe is full, `write` fails with `EAGAIN`, which is fine: a full pipe means the loop already has a wake pending.
- **Coalesced.** A hundred wakes may produce one wake-handler call. The handler must therefore process *everything* queued, not "one item per wake". The resolver's handler drains its whole completion ring (chapter 6).
- **Bounded.** The drain stops after 64 KiB even if producers keep writing; leftover bytes keep the pipe readable for the next iteration, so the loop still serves other descriptors (NFR-006).
- **One handler.** A second `selector_set_wake_handler` returns `SELECTOR_IARGS` until the first is cleared with `NULL`. So one selector has at most one resolver.

### No lost wake-ups

The classic race: the main loop checks `if (stop) break;`, the signal arrives and sets `stop`, then the loop enters `poll` with no timeout and sleeps forever. The byte in the pipe closes this race. If the signal handler runs before `poll`, the byte is already in the pipe and `poll` returns at once.

If the signal arrives *during* `poll`, `poll` fails with `EINTR`. `selector_select` then polls once more with timeout 0, so the byte the handler just wrote is collected and the wake handler runs in the same call (criterion 41 as amended on the `feat/selector-wake` branch). `socks5d`'s handler sets a `volatile sig_atomic_t` flag and calls `selector_wake` through a pointer stored before the handler is installed (spec 0003).

### `selector_notify_block`

The wake handler runs on the loop thread, so it may call any selector function. To hand a result to a specific registration it calls:

```c
selector_status selector_notify_block(fd_selector s, selector_id id);
```

which calls that registration's `handle_block` only if `id`'s generation is still live, and returns `SELECTOR_STALE` otherwise (criterion 42). It is loop-thread only. The course version was called from worker threads, keyed by fd, allocated a node per notification, delivered them in LIFO order, and called `handle_block` with a mutex held without checking it for NULL.

### Why this design

| Option | Why not |
|---|---|
| Signals to interrupt `pselect` (the course code: `pthread_kill(selector_thread, SIGALRM)`) | `SIGALRM` interrupts arbitrary system calls everywhere; `sigprocmask` is unspecified in a multithreaded process; `pthread_kill` to a zero thread id is undefined. ADR-0003 removes signal-based wake-up. |
| `eventfd` (Linux) | Not POSIX and absent on macOS (NFR-023). |
| Polling a shared flag with a short `poll` timeout | Adds latency to every resolution and burns CPU while idle. |
| **Self-pipe (chosen)** | Plain POSIX, signal-safe, thread-safe, coalescing, and it turns an outside event into ordinary descriptor readiness. |

### Pitfalls

- **Stop producers before `selector_destroy`.** It closes the pipe. A worker or a signal handler that wakes afterwards writes to a closed, possibly reused, descriptor. The resolver joins its workers in `resolver_destroy`, which is why it is destroyed before the selector; a program's signal handlers must likewise be unable to fire once the selector is gone.
- **Doing work in the signal handler.** Set a flag and wake. Logging, freeing or touching sessions there is not async-signal-safe.
- **Assuming one wake per event.** Drain the whole queue in the handler.

## Part 2: deadlines

### The problem

Every phase of a session has a time limit (NFR-008): 10 s for the handshake, 5 s per connection attempt, 5 s for name resolution, 300 s of relay silence. A peer that sends half a message and stops must not hold a session forever, and spending a thread or a timer descriptor per session is not allowed.

### How it works

Each registration carries at most one one-shot deadline (ADR-0017: no separate timer module):

```c
selector_status selector_set_timeout(fd_selector s, int fd, uint32_t ms);   /* 0 clears */
```

```c
/* src/core/selector.c, condensed */
selector_status selector_set_timeout(fd_selector s, int fd, uint32_t ms) {
    ...
    if (ms == 0) { slot->deadline_ns = 0; return SELECTOR_SUCCESS; }
    if (slot->handler->handle_timeout == NULL) return SELECTOR_IARGS;
    slot->deadline_ns = monotonic_ns() + (int64_t)ms * NS_PER_MS;
    return SELECTOR_SUCCESS;
}
```

`selector_select` turns the nearest deadline into the `poll` timeout, rounding *up* to whole milliseconds:

```c
static int poll_timeout(fd_selector s, int64_t now) {
    int64_t earliest = INT64_MAX;
    for (size_t i = 0; i < s->length; i++) { ... }      /* O(n), like poll itself */
    if (earliest == INT64_MAX) return -1;               /* no deadline: sleep until I/O */
    if (earliest <= now) return 0;
    const int64_t ms = (earliest - now - 1) / NS_PER_MS + 1;
    return ms > INT_MAX ? INT_MAX : (int)ms;
}
```

After `poll` returns it reads the clock once, runs the I/O pass, then the deadline pass:

```c
static void dispatch_timeout(fd_selector s, selector_id id, int64_t now) {
    struct slot *slot = find_id(s, id);
    if (slot != NULL && slot->deadline_ns != 0 && slot->deadline_ns <= now) {
        slot->deadline_ns = 0;                           /* one-shot: clear before calling */
        struct selector_key key = {.s = s, .fd = id.fd, .data = slot->data, .id = id};
        slot->handler->handle_timeout(&key);
    }
}
```

The pass covers `OP_NOOP` registrations too, so a session in `RESOLVING`, which polls for nothing, still times out (criterion 40). The state machine does not set deadlines itself; each state's `on_arrival` calls `selector_set_timeout` (ADR-0021, chapter 5).

### Why these choices

- **`CLOCK_MONOTONIC`.** The wall clock can jump: NTP steps it, an administrator sets it. A step backwards would stretch every deadline; a step forwards would fire them all. The monotonic clock only moves forward. (The log uses `CLOCK_REALTIME`, because a log timestamp is for humans.)
- **Round up.** With truncation, a deadline 0.4 ms away gives `poll(…, 0)`, which returns at once with the deadline not yet due, and the loop spins until it is. Rounding up costs at most 1 ms of lateness and never spins.
- **Timeouts after I/O.** Suppose a client has been silent for 9.999 s of its 10 s handshake window, and its byte arrives in the same `poll` wake-up in which the deadline passes. The I/O pass runs first; the session reads the byte and its handler re-arms or clears the deadline. When the deadline pass looks, the deadline is no longer due, so the session is not killed for silence in the very iteration it spoke. Firing timeouts first would close live sessions under load, exactly when iterations get long.
- **Clear before calling.** A `handle_timeout` that re-arms (the relay's idle check re-arms for the remaining time, spec 0003) sets a fresh deadline that must not be wiped afterwards.
- **One deadline per registration, in the slot.** A heap or timer wheel would make the nearest-deadline lookup O(log n) or O(1), but the scan is the same O(n) order as `poll`, and the per-slot field needs no allocation and no cancellation bookkeeping when a registration goes away.

| Option | Why not |
|---|---|
| One timer descriptor per session (`timerfd`) | Linux-only and doubles the descriptor count. |
| A separate timer module with its own heap | Another structure to keep consistent with unregistration; rejected in ADR-0017. |
| `SIGALRM` | Signal-based, the same problems as above. |

### Pitfalls

- **Setting a deadline without `handle_timeout`.** It is rejected with `SELECTOR_IARGS` (criterion 39), not silently ignored.
- **Expecting a periodic timer.** Deadlines are one-shot. Re-arm from `handle_timeout` if you need a period.
- **Deadlines on a descriptor you are about to unregister.** They vanish with the slot; nothing to clean up.
- **Base time.** The current code measures `ms` from the clock at the moment `selector_set_timeout` is called. The 0002 design text says "after the current loop time". The difference is at most one iteration's processing time, in the safe direction (later, never earlier).

## Try it

- `tests/core/selector_wake_test.c`, `wake_from_a_worker_or_signal_runs_callback_on_the_loop`: one wake from a second thread, one from a `SIGUSR1` handler, each runs the wake handler once on the loop.
- `wake_keeps_errno_and_does_not_block_when_the_pipe_is_full`: 100 000 wakes on a full pipe coalesce into one call and leave `errno` untouched.
- `block_notifications_only_dispatch_to_the_live_owner`: a stale `selector_id` gets `SELECTOR_STALE`.
- `tests/core/selector_timeout_test.c`, `deadlines_wake_poll_even_with_no_io_interest_and_fire_once` and `io_dispatch_can_replace_an_expired_deadline_before_timeout_dispatch` (the "timeouts after I/O" rule as a test).

Next: [5. The state machine](05-state-machine.md).
