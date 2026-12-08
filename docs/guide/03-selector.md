# 3. The selector

## The problem

Something has to wait on a thousand descriptors at once and tell each owner when its descriptor is ready, without ever blocking on one of them (C-005, NFR-001). That is the selector, `src/core/selector.{c,h}`. It keeps the course API shape from patch 0007 (register a descriptor with an `fd_handler` and an interest set, then call `selector_select` in a loop) on a new backend (ADR-0003).

It also has to survive its own callbacks. A handler may close its descriptor, close a *different* one, accept a new connection that reuses a just-closed number, or register so many descriptors that the tables grow. The course selector got several of these wrong, and the audit reproduced heap overflows and a resolver result delivered to the wrong **session**.

## The interface

```c
/* src/core/selector.h */
typedef enum { OP_NOOP = 0, OP_READ = 1 << 0, OP_WRITE = 1 << 1 } fd_interest;
typedef struct { int fd; uint32_t gen; } selector_id;

struct selector_key { fd_selector s; int fd; void *data; selector_id id; };

typedef struct fd_handler {
    void (*handle_read)(struct selector_key *key);
    void (*handle_write)(struct selector_key *key);
    void (*handle_block)(struct selector_key *key);
    void (*handle_close)(struct selector_key *key);
    void (*handle_timeout)(struct selector_key *key);
} fd_handler;

selector_status selector_register(fd_selector s, int fd, const fd_handler *h,
                                  fd_interest interest, void *data, selector_id *id_out);
selector_status selector_unregister_fd(fd_selector s, int fd);
selector_status selector_set_interest(fd_selector s, int fd, fd_interest interest);
selector_status selector_set_interest_key(struct selector_key *key, fd_interest interest);
selector_status selector_select(fd_selector s);   /* one iteration */
```

The `fd_handler` is the "small interface" from `AGENTS.md`: a static table of function pointers that the owner registers. The selector never reaches into the owner; the owner never reaches into the selector's tables. It is also the only way `core/` calls upward (ADR-0017).

## Why `poll`

ADR-0003 compares three backends:

| Backend | Verdict |
|---|---|
| `select`/`pselect` (the course code) | An `fd_set` is a bitmap of `FD_SETSIZE` bits, 1024 on Linux and macOS. `FD_SET` on descriptor 1024 or above is undefined behaviour and in practice writes past the bitmap. The required load needs about 1010 descriptors, so the design would top out near 510 sessions and the stress test would measure the bitmap instead of the server. The sets are also rebuilt on every iteration. |
| **`poll` (chosen)** | POSIX.1-2008, identical on Linux and macOS (NFR-023). No limit on descriptor *values*; the count is bounded only by `RLIMIT_NOFILE` (NFR-002). Cost is O(n) per call, microseconds at a few thousand descriptors. |
| epoll (Linux) + kqueue (macOS) | O(active) per wake-up, the right tool for tens of thousands of connections. It means two non-POSIX backends to write and test, and its advantage appears far beyond the required load. It stays an extension behind the same API (`docs/extensions.md`). |

## How it works

### Two tables

```c
/* src/core/selector.c */
struct slot {                  /* indexed by descriptor number */
    const fd_handler *handler; /* NULL = free */
    void *data;
    uint32_t gen;              /* bumped on every unregister */
    fd_interest interest;
    size_t index;              /* position in pfds/ids */
    int64_t deadline_ns;       /* chapter 4 */
};

struct fdselector {
    struct slot *slots; size_t slots_cap;   /* sparse, by fd */
    struct pollfd *pfds; selector_id *ids;  /* dense, one entry per registration */
    size_t length, capacity, count;
    bool dispatching, destroying, dirty;
    ...
};
```

- `slots` answers "what is registered on fd *k*?" in O(1). It grows to the next power of two that holds the descriptor, and only below the soft `RLIMIT_NOFILE` (`SELECTOR_MAXFD` above it). The new tail is zeroed, so a fresh slot is free with generation 0. The course check was `fd > size` instead of `fd >= size`: one past the end (audit selector #1, criterion 30).
- `pfds` is the array handed to `poll`. `ids[i]` records which registration owns `pfds[i]`, as a `{fd, gen}` pair captured at registration time.
- Every public entry point checks the descriptor against the table first: a negative fd gives `SELECTOR_IARGS`, an unknown or out-of-range one `SELECTOR_NOTREG` (criterion 31). `selector_set_interest(s, 900, ...)` on a fresh selector used to write far outside the course tables.

### Interest and `OP_NOOP`

```c
static void update_interest(fd_selector s, int fd, struct slot *slot, fd_interest interest) {
    slot->interest = interest;
    s->pfds[slot->index].fd = interest == OP_NOOP ? -1 : fd;
    s->pfds[slot->index].events =
        (interest & OP_READ ? POLLIN : 0) | (interest & OP_WRITE ? POLLOUT : 0);
}
```

`poll` reports `POLLHUP` and `POLLERR` even when `events` is 0. A registration that wants nothing right now (a session waiting for its resolver, the log sink with nothing to write) would otherwise wake the loop on every iteration once its peer hangs up: a busy loop. Setting `pollfd.fd = -1` makes `poll` skip the entry entirely (criterion 35). Deadlines still apply to such registrations (chapter 4).

Interest is validated against the handler: asking for `OP_READ` without `handle_read` is `SELECTOR_IARGS` at register time and at every `selector_set_interest` (criterion 32). The course code only `assert`ed this, so release builds dropped the event.

### One iteration

![One selector_select iteration](../diagrams/selector-dispatch.svg)

`selector_select` does one `poll` and dispatches what it reported:

1. **Timeout.** The nearest deadline, or -1 when there is none (chapter 4).
2. **`poll`.** On `EINTR` it polls once more with timeout 0, so a wake byte written by the signal handler that interrupted it is dispatched in the same call (chapter 4). Any other failure returns `SELECTOR_IO`, and the caller logs and shuts down.
3. **I/O pass** over the entries that existed when `poll` was called.
4. **Deadline pass** (chapter 4).
5. **Compaction** of entries unregistered during the passes.

The caller owns the loop: `while (!stop) selector_select(s);`.

### Dispatch rules

```c
static void dispatch(fd_selector s, selector_id id, short events) {
    struct slot *slot = find_id(s, id);          /* NULL if gone or a different generation */
    if (slot == NULL || events == 0) return;
    if (events & POLLNVAL) {
        log_emit(LOG_LEVEL_ERROR, "poll reported an invalid descriptor %d", id.fd);
        (void)selector_unregister_fd(s, id.fd);
        return;
    }
    if (slot->interest == OP_NOOP) return;
    const bool error_or_hangup = (events & (POLLERR | POLLHUP)) != 0;
    struct selector_key key = {.s = s, .fd = id.fd, .data = slot->data, .id = id};
    if ((slot->interest & OP_READ) && ((events & POLLIN) || error_or_hangup)) {
        slot->handler->handle_read(&key);
        if (error_or_hangup) return;
    }
    slot = find_id(s, id);                       /* re-check: the read handler may have closed it */
    if (slot != NULL && (slot->interest & OP_WRITE) && ((events & POLLOUT) || error_or_hangup)) {
        key = (struct selector_key){.s = s, .fd = id.fd, .data = slot->data, .id = id};
        slot->handler->handle_write(&key);
    }
}
```

- **Read, then write**, at most once each per iteration (criterion 44).
- **Hang-up and error go to the read handler** when there is read interest, because `recv` is what reports EOF or the error; otherwise to the write handler (criterion 35).
- **`POLLNVAL`** means someone closed a descriptor without unregistering it. The selector logs it and unregisters that one registration, calling its `handle_close`; everything else keeps running (criterion 36). In the course code one `EBADF` ended the whole server.
- **Every callback is followed by a fresh lookup.** The slot pointer from before the callback may be stale: the handler may have unregistered the descriptor, or grown `slots` with `realloc`.

### The fd-reuse problem and generation ids

Descriptor numbers are recycled. `close(7)` followed by `accept` will very likely return 7 again. Consider one iteration in which `poll` reported fd 7 readable and writable:

1. `handle_read` for session A on fd 7 sees EOF, unregisters and closes fd 7.
2. In the same callback (or a later one in the same pass), an accept returns a new client B, also on fd 7, and registers it.
3. The dispatcher moves on to the write half of fd 7's entry.

Keyed by descriptor alone, step 3 calls B's `handle_write` with A's stale `revents`. The same mistake one level up is worse: the course `selector_notify_block` was keyed by fd, so a DNS answer for a session that had already closed went to whichever session now owned the number (audit selector #3).

The generation fixes both. Unregister bumps the slot's `gen`:

```c
*slot = (struct slot){.gen = slot->gen + 1};
```

A `selector_id` is `{fd, gen}`. `find_id` accepts it only while the slot's generation matches, so A's old id stops matching the instant A unregisters, and B's registration gets a new id. Concretely:

- The I/O pass iterates `ids[i]`, snapshots taken at registration, and skips an entry whose generation no longer matches (criterion 34).
- The pass covers only indices below the length at `poll` time. B's new entry is appended after them, so it is not dispatched with events from a `poll` that never looked at it.
- Unregistering marks the dense entry dead (`ids[i].fd = -1`, `pfds[i].fd = -1`) instead of moving entries mid-pass; compaction runs after the passes (`dirty`).
- Id-based calls, `selector_set_interest_key` and `selector_notify_block`, return `SELECTOR_STALE` for an old generation (criteria 33, 42). Chapter 6 shows how the resolver relies on this.

### Close exactly once

```c
selector_status selector_unregister_fd(fd_selector s, int fd) {
    ...
    void (*close_handler)(struct selector_key *) = slot->handler->handle_close;
    struct selector_key key = {.s = s, .fd = fd, .data = slot->data, .id = s->ids[slot->index]};
    s->pfds[slot->index].fd = -1;
    s->ids[slot->index].fd = -1;
    *slot = (struct slot){.gen = slot->gen + 1};    /* free before the callback runs */
    s->count--;
    s->dirty = true;
    if (close_handler != NULL) close_handler(&key);
    if (!s->dispatching && !s->destroying && s->dirty) compact(s);
    return SELECTOR_SUCCESS;
}
```

The slot is cleared *before* `handle_close` runs. If `handle_close` (or anything it calls) unregisters the same descriptor again, it gets `SELECTOR_NOTREG` and nothing runs twice. If it unregisters the session's *other* descriptor, that one closes normally. So `handle_close` runs exactly once per registration on every path (criterion 38, NFR-017).

`selector_destroy` unregisters every live slot in ascending order, then closes the self-pipe and frees its tables. Registrations that a `handle_close` already unregistered are skipped because their slots are free. The `destroying` flag makes a nested `selector_destroy` a no-op and blocks new registrations. Calling `selector_destroy` from inside a callback is defined behaviour: no callback runs on freed selector memory, and each `handle_close` still runs once. (The 0002 design text and the current header still say "not from inside a callback"; the fix being applied makes it safe.)

Ownership rules: the selector owns its tables and its self-pipe, never the caller's descriptors. `handle_close` is where the owner closes its descriptor and frees its `data`.

## Pitfalls

- **Caching a `struct slot *` or the `data` pointer across a callback.** Look it up again; it may be freed or moved.
- **Closing before unregistering.** The next `poll` reports `POLLNVAL`; it is handled, but logged as an error. Unregister first, close in `handle_close`.
- **Keying anything long-lived by fd.** Use `selector_id`. An fd outlives nothing.
- **`OP_NOOP` plus a hung-up peer used to spin.** If you write your own backend, keep the `fd = -1` trick.
- **Calling `selector_select` re-entrantly.** It returns `SELECTOR_IARGS` while dispatching.

## Try it

- `tests/core/selector_test.c`, `dispatch_skips_a_replaced_descriptor_until_the_next_poll`: a read handler replaces its descriptor, and the old entry's write handler is not called.
- `registrations_are_validated_and_reused_ids_are_stale`: overflow probes from the audit, `SELECTOR_FDINUSE`, missing handlers, stale ids.
- `hangup_and_invalid_descriptors_leave_other_registrations_usable`: `POLLHUP` on a read registration, an `OP_NOOP` registration that must not wake, and a closed-without-unregister descriptor (`POLLNVAL`) that is unregistered once.
- `selector_keeps_more_than_1024_registrations`: raises the soft limit and goes past `FD_SETSIZE` (skips with a message when the hard limit is too low).

Next: [4. Wake-ups and deadlines](04-wakeups-and-deadlines.md).
