# 6. The resolver pool

## The problem

A SOCKS5 request can name its **destination** by domain name (ATYP `0x03`, FR-005). Turning `example.org` into addresses means `getaddrinfo`, and `getaddrinfo` blocks: it reads `/etc/hosts`, talks to DNS servers, retries, and an unreachable server costs about 5 s per try (ADR-0004). POSIX offers no non-blocking variant. Calling it on the loop thread would freeze every session for the duration (C-005, NFR-006).

So name resolution is the one job that runs on other threads. NFR-001 allows exactly that: a bounded pool of resolver workers and nothing else. `src/core/resolver.{c,h}` is the pool (spec 0002 task T10).

## The interface

```c
/* src/core/resolver.h, condensed, with explanatory comments added */
struct resolver_config {
    unsigned workers;            /* default 16 */
    unsigned queue_capacity;     /* default 1024 */
    resolver_lookup_fn lookup;   /* NULL = getaddrinfo; tests inject a stub */
};

/* A zeroed id is never valid: resolver_cancel and resolver_take on it return RESOLVER_STALE. */
typedef struct { uint32_t slot; uint32_t gen; } resolver_job_id;

struct resolver_result {
    int gai_error;               /* 0 or an EAI_* code */
    int sys_errno;               /* errno when gai_error == EAI_SYSTEM */
    struct addrinfo *addrs;      /* the caller owns it after resolver_take */
    uint32_t latency_ms;         /* submit to completion, queue wait included (FR-021) */
};

struct resolver *resolver_new(fd_selector s, const struct resolver_config *cfg);
void resolver_destroy(struct resolver *r);
enum resolver_status resolver_submit(struct resolver *r, const char *host, uint16_t port,
                                     selector_id owner, resolver_job_id *out);
enum resolver_status resolver_take(struct resolver *r, resolver_job_id id, struct resolver_result *out);
enum resolver_status resolver_cancel(struct resolver *r, resolver_job_id id);
```

Every function runs on the loop thread. The worker threads are private to `resolver.c`.

## How it works

### Fixed memory

`resolver_new` allocates everything once: `workers + queue_capacity` job slots, a FIFO work ring and a FIFO completion ring of slot indices (each as large as the slot array, so a completion can never overflow), a batch array for draining, and the thread handles (criterion 50). After that, nothing is allocated per job. A free list threads through the unused slots.

`resolver_submit` copies the host (1 to 255 bytes, else `RESOLVER_IARGS`) and the port as text into a free slot, pushes the slot on the work ring and signals a worker. If the queue is at `queue_capacity` or no slot is free it returns `RESOLVER_FULL` at once, and the session answers reply `0x01` (NFR-012, criterion 51). That is the bound: in a burst of 5000 name requests, those beyond the free slots and the queue limit fail at once instead of each costing a thread.

### The job lifecycle

![Resolver job lifecycle](../diagrams/resolver-job-lifecycle.svg)

| From | Event | To | Thread |
|---|---|---|---|
| `FREE` | `resolver_submit` | `QUEUED` | loop |
| `QUEUED` | a worker pops it | `RUNNING` | worker |
| `QUEUED` | `resolver_cancel` | `FREE`, removed from the ring | loop |
| `RUNNING` | `resolver_cancel` | `RUNNING`, `cancelled = true` | loop |
| `RUNNING` | the lookup returns | `DONE`, pushed on the completion ring, then `selector_wake` | worker |
| `DONE` | `resolver_cancel` | `DONE`, `cancelled = true` | loop |
| `DONE` | drain, cancelled | `FREE`, `freeaddrinfo` | loop |
| `DONE` | drain, not cancelled | `READY`, `selector_notify_block(owner)` | loop |
| `READY` | `resolver_take` inside `handle_block` | `FREE`, the caller owns `addrs` | loop |
| `READY` | `handle_block` returned without taking, or the owner is stale or has no `handle_block` | `FREE`, `freeaddrinfo` | loop |

A worker:

```c
/* src/core/resolver.c, run_worker, condensed */
const uint32_t index = pop(&r->work);
struct job *job = &r->jobs[index];
job->state = JOB_RUNNING;
(void)pthread_mutex_unlock(&r->mutex);

struct resolver_result result = {0};
result.gai_error = r->lookup(job->host, job->port, &hints, &result.addrs);
result.sys_errno = result.gai_error == EAI_SYSTEM ? errno : 0;
result.latency_ms = latency_ms(&job->submitted);

(void)pthread_mutex_lock(&r->mutex);
job->result = result;
job->state = JOB_DONE;
push(&r->completed, index);
(void)pthread_mutex_unlock(&r->mutex);
selector_wake(r->selector);
```

The lookup runs with the mutex released, so a slow `getaddrinfo` holds up nothing but its own worker.

The hints are `AF_UNSPEC`, `SOCK_STREAM` and `AI_NUMERICSERV`, so the port is never looked up as a service name and both IPv4 and IPv6 answers come back (criterion 52).

On the loop, the wake handler (`drain_completed`) copies the whole completion ring into the batch array under the lock, releases the lock, and processes the batch (criterion 53):

```c
/* src/core/resolver.c */
static void complete_job(struct resolver *r, uint32_t index) {
    (void)pthread_mutex_lock(&r->mutex);
    struct job *job = &r->jobs[index];
    if (job->cancelled) {
        struct addrinfo *addrs = release_job(r, index);
        (void)pthread_mutex_unlock(&r->mutex);
        free_addresses(addrs);
        return;
    }
    const selector_id owner = job->owner;
    const resolver_job_id id = {.slot = index, .gen = job->generation};
    job->state = JOB_READY;
    (void)pthread_mutex_unlock(&r->mutex);

    const selector_status notified = selector_notify_block(r->selector, owner);
    if (notified == SELECTOR_STALE) {
        log_emit(LOG_LEVEL_WARN, "resolver result belongs to stale descriptor %d", owner.fd);
    } else if (notified == SELECTOR_IARGS) {
        log_emit(LOG_LEVEL_WARN, "resolver result for descriptor %d discarded: no block handler",
                 owner.fd);
    }

    (void)pthread_mutex_lock(&r->mutex);
    job = find_job(r, id);
    struct addrinfo *discarded = job != NULL ? release_job(r, index) : NULL;
    (void)pthread_mutex_unlock(&r->mutex);
    free_addresses(discarded);
}
```

`selector_notify_block` runs with the lock released. Afterwards the job is looked up again by `{slot, gen}`, because `handle_block` may have taken it with `resolver_take`, which frees the slot and bumps its generation.

The session's `handle_block` (through `stm_handler_block`) calls `resolver_take`, which hands over the result exactly once and frees the slot (criterion 54). If it does not, the owner is gone (`SELECTOR_STALE`, criterion 56), or the owner has no `handle_block` (`SELECTOR_IARGS`), the resolver frees the result itself and, in the last two cases, logs a warning. Either way there is exactly one `freeaddrinfo` per result (NFR-017).

### Two kinds of identity

Two different races are closed by two generation counters.

- **The owner.** A job remembers its owner as a `selector_id`, not an fd. If the client disconnects and its fd is reused before the answer arrives, `selector_notify_block` returns `SELECTOR_STALE` and the new session never sees the old answer (criterion 56). This is the audit's reproduced fd-keyed bug (chapter 3).
- **The job.** A `resolver_job_id` is `{slot, gen}`, and a slot's generation is bumped every time it returns to `FREE`. A session that cancels or takes with an id from a previous use of the slot gets `RESOLVER_STALE` instead of acting on someone else's job. `resolver_new` starts every generation at 1, and the bump skips 0 when it wraps, so an all-zero `resolver_job_id`, the value of a freshly zeroed session struct, never names a live job:

```c
/* src/core/resolver.c */
/* Generation 0 is reserved so a zero-initialized resolver_job_id never names a job. */
static uint32_t next_generation(uint32_t generation) {
    return generation == UINT32_MAX ? 1 : generation + 1;
}
```

### Cancellation

A session that ends while its name resolves (client disconnect, handshake deadline, `USER DEL`, shutdown) calls `resolver_cancel` (ADR-0021 "Interruptions"). What happens depends on where the job is (criterion 55):

- `QUEUED`: removed from the work ring and freed at once; no worker ever sees it.
- `RUNNING`: the worker cannot be interrupted inside `getaddrinfo`, so the job is only flagged. When it completes, the drain frees the result instead of delivering it.
- `DONE` but not yet drained: flagged the same way.
- `READY`, already cancelled, already finished, or an unknown id: `RESOLVER_STALE`.

### Shutdown

`resolver_destroy` sets `stopping`, wakes every worker, removes its wake handler from the selector, joins every worker, and frees every result still held in any state, without calling `handle_block` (criterion 57, FR-012). Joining can wait for the slowest `getaddrinfo` in flight; that is acceptable at shutdown because the loop has stopped serving sessions. If `resolver_destroy` is called from inside a `handle_block` (a session that triggers shutdown), the destroy is deferred until the drain unwinds, because the drain still owns its batch; the rest of that batch is not delivered. `resolver.h` adds the matching rule: that `handle_block` must not destroy the selector, because the resolver must be gone before its selector is (see the order below).

Order matters: destroy the resolver before the selector, so no worker can call `selector_wake` on a closed pipe (chapter 4).

### Signals

Workers are created with every signal blocked (`pthread_sigmask` around `pthread_create`, then restored), so `SIGINT` and `SIGTERM` are always delivered to the loop thread, whose handler wakes the selector (criterion 50).

## Why this design

From ADR-0004:

| Option | Why not |
|---|---|
| One detached thread per lookup (the course code) | 500 sessions resolving means 500 threads; shutdown cannot join them; a result can arrive for a session already freed (use-after-free). |
| **Bounded pool with completion queue and cancellation flag (chosen)** | Fixed memory and threads, clean shutdown by joining, the disconnect race closed by the flag and the generations, and a full queue reported as `0x01`. |
| `getaddrinfo_a` | glibc only, absent on macOS, and threads underneath anyway. |
| Our own non-blocking DNS client over UDP | Fully event-driven, but it means the DNS wire format, `resolv.conf`, `/etc/hosts`, search domains, A and AAAA, retries and TCP fallback: a project of its own. |
| c-ares | Mature, but needs **course staff** approval (C-003) and adds a dependency for about 200 lines of ours. |

Smaller choices inside the pool:

- **FIFO rings, not a stack.** The course completion list was LIFO, so under load the oldest answers waited longest.
- **Drain outside the lock.** `handle_block` runs session code, which may call `resolver_submit` or `resolver_cancel`; those take the same non-recursive mutex. Calling `handle_block` with the lock held, as the course code did, deadlocks.
- **Injectable `lookup`.** Tests pass a stub that blocks on a condition variable, so they can hold a job in `RUNNING` and cancel it deterministically.

## Pitfalls

- **Calling `resolver_take` outside `handle_block`.** By then the drain has already freed the unclaimed result; you get `RESOLVER_STALE`.
- **Forgetting to cancel when a session ends.** Nothing leaks, but the worker still runs to completion and the drain logs a stale-owner warning. Spec 0003's `socks5_session_end` cancels whenever `job_pending` is set.
- **Logging from a worker.** `log_emit` is loop-thread only (chapter 7). Workers report through the job result.
- **Timeouts.** The resolver has none. The 5 s resolution deadline belongs to the session's `RESOLVING` state, which cancels the job when it fires (NFR-008, ADR-0021).

## Try it

All in `tests/core/resolver_test.c`; run them under `make tsan` as well (criterion 58).

- `resolver_delivers_an_owned_address_result_exactly_once`.
- `queued_running_and_done_jobs_can_be_cancelled_without_delivering_stale_results`: one case per cancellation state.
- `zeroed_job_id_never_cancels_the_live_job_in_slot_zero`.
- `host_length_is_bounded_at_255_bytes` and `null_config_uses_defaults_and_empty_pools_are_rejected`.
- `owner_without_block_handler_has_its_result_freed_and_logged` and `unclaimed_results_are_released_and_shutdown_discards_jobs`.
- `single_worker_delivers_in_fifo_order` and `several_workers_deliver_every_job_exactly_once`.
- `owner_can_request_shutdown_while_a_completion_is_being_delivered`: the deferred destroy.
- `shutdown_joins_a_running_lookup_and_ignores_queued_work`.

Next: [7. Logging](07-logging.md).
