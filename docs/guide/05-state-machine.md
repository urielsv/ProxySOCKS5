# 5. The state machine

## The problem

A **session** goes through a dozen phases: method negotiation, authentication, the request, resolution, connection attempts, the reply, the relay, a failure reply and a lingering close (ADR-0021). The selector only says "fd 7 is readable". Something has to route that event to the code for the *current* phase, run setup and teardown when the phase changes, and do it without the session's handlers becoming one giant `switch`.

`src/core/stm.{c,h}` is that engine, patch 0008 of the **course material** with its defects fixed and timeouts added (spec 0002 task T9).

## How it works

A machine is a table of states, indexed by state number:

```c
/* src/core/stm.h */
struct state_definition {
    unsigned state;
    void (*on_arrival)(unsigned state, struct selector_key *key);
    void (*on_departure)(unsigned state, struct selector_key *key);
    unsigned (*on_read_ready)(struct selector_key *key);
    unsigned (*on_write_ready)(struct selector_key *key);
    unsigned (*on_block_ready)(struct selector_key *key);
    unsigned (*on_timeout)(struct selector_key *key);
};

struct state_machine {
    unsigned initial;
    unsigned error_state;
    unsigned states_count; /* a count: valid states are 0 .. states_count - 1 */
    const struct state_definition *states;
    const struct state_definition *current; /* NULL until the first event */
    bool closed;    /* set by stm_handler_close before it runs on_departure */
    bool departing; /* true while on_departure runs; events do nothing, close skips the hook */
};
```

`states[i].state` must equal `i` (criterion 45), and each event handler returns the next state.

The owner embeds a `struct state_machine` and forwards its five selector callbacks:

```c
/* illustrative: the pattern spec 0003 uses for both of a session's descriptors */
static void session_read(struct selector_key *key)    { stm_handler_read(&SESSION(key)->stm, key); }
static void session_write(struct selector_key *key)   { stm_handler_write(&SESSION(key)->stm, key); }
static void session_block(struct selector_key *key)   { stm_handler_block(&SESSION(key)->stm, key); }
static void session_timeout(struct selector_key *key) { stm_handler_timeout(&SESSION(key)->stm, key); }
static void session_close(struct selector_key *key)   { /* drop a reference; free at zero */ }

static const fd_handler session_handler = {
    .handle_read = session_read, .handle_write = session_write,
    .handle_block = session_block, .handle_close = session_close,
    .handle_timeout = session_timeout,
};
```

Every `stm_handler_*` does the same thing (`dispatch` in `src/core/stm.c`):

1. On the first event, run `on_arrival(initial)`.
2. Call the current state's handler for this event. It does its I/O and returns the next state.
3. If the handler is missing, or returns a state `>= states_count`, log an error and use `error_state` (criterion 47).
4. If the next state differs, run `on_departure(old)` then `on_arrival(new)` (criterion 46).

`stm_handler_close` runs `on_departure` of the current state once and marks the machine closed; every later call is a no-op (criterion 49). A session closed before its first event runs neither hook.

### Arrival sets interest and deadline

The engine knows nothing about descriptors or time. Each state's `on_arrival` declares what the state waits for, and that is how ADR-0021's rule "every state declares its read/write interest and its deadline" is enforced:

```c
/* illustrative; spec 0003 owns the real code */
static void hello_read_arrival(unsigned state, struct selector_key *key) {
    struct socks5_session *s = SESSION(key);
    selector_set_interest(key->s, s->client_fd, OP_READ);
    selector_set_timeout(key->s, s->client_fd, remaining_ms(s->handshake_end_ms));
}
```

`RESOLVING` arrives with `OP_NOOP` and the resolve deadline; `CONNECTING` puts the deadline on the attempt socket instead (spec 0003 "States"). Since a registration has one deadline (chapter 4), a state change replaces it. A self-transition, a handler that returns the current state, runs no hooks, so it leaves the deadline that `on_arrival` set untouched.

### The error state

When a handler is missing or returns an out-of-range state, the engine logs an error naming the state and the event and moves to `error_state` (criterion 47). The rule written in `stm.h`:

> `error_state`'s `on_arrival` must clear interest or end the session, otherwise level-triggered `poll` keeps reporting the same event.

`poll` is level-triggered: a readable descriptor stays readable until someone reads it. An error state that keeps `OP_READ` without a read handler would get the same event on every iteration, fail again, log again and spin. For sessions `error_state` is `DONE`, whose arrival ends the session.

## The owner-release rule

The terminal state's `on_arrival` usually ends the session: `DONE` calls `socks5_session_end`, which unregisters both descriptors, whose `handle_close` drops the last reference, which frees the session, and the `struct state_machine` inside it.

So after the last callback the engine runs, the memory it was working on may be gone. `stm.h` states which callback may do that:

> Only `on_arrival` of a transition target may free the owner of the machine; event handlers, the initial arrival and `on_departure` must not, because dispatch reads the machine after them.

Look at `dispatch` in `src/core/stm.c` to see why. After the initial arrival it reads `stm->closed`; after an event handler it reads `stm->states_count` and `stm->closed`; after `on_departure` it clears `departing` and reads `closed`. Only the arrival of a transition target is the last thing it does:

```c
/* src/core/stm.c, end of dispatch */
if (!stm->closed && next != old->state) {
    if (old->on_departure != NULL) {
        stm->departing = true;
        old->on_departure(old->state, key);
        stm->departing = false;
    }
    if (!stm->closed) {
        /* A terminal arrival can release the session that owns the STM. */
        arrive(stm, next, key);
        return next;
    }
}
return stm_state(stm);
```

`departing` also covers the other re-entrant path: an `on_departure` that closes the machine does not get its hook run a second time by `stm_handler_close`, and any event that arrives while a departure runs does nothing. Event handlers, the initial arrival and `on_departure` may *close* the machine (through `stm_handler_close`), but must leave freeing the owner to a later arrival or to the owner's `handle_close`.

Callers follow the rule too: a session's `handle_read` forwards to `stm_handler_read` and returns, without reading the session afterwards. The same rule holds one layer down. The selector reads nothing from a registration after its `handle_close` (chapter 3), and the resolver re-looks-up its job after `handle_block` instead of using a pointer it held before (chapter 6).

## Why this design

| Option | Why not |
|---|---|
| One handler with a `switch (state)` per event | Works for three states. With twelve, entry and exit actions get duplicated or forgotten, and it is easy to set the wrong interest after a transition. |
| `abort()` on an invalid transition (the course code) | One programming error in one session kills every session. ADR-0021 and NFR-006 favour isolating the failure: log, go to `error_state` (`DONE` for sessions), release that one session. |
| A debug-only assertion for invalid transitions (the audit's suggestion) | Behaviour would differ between `debug` and `release` (where `NDEBUG` removes it), so one test could not cover all profiles. The same log-and-error path runs in every profile (0002 design, "Decisions"). |
| Deadlines owned by the engine | The engine would need the selector and a per-state duration table. Arrival hooks already know both; keeping the engine pure keeps it testable with no descriptors. |

Other fixes from the audit: `stm.h` defined a global object, so two translation units including it failed to link (criterion 3); `max_state` was used both as a count and as an index, which forbade the last state as initial (criterion 45); `on_departure` could run twice on close.

## Pitfalls

- **`states[i].state != i`.** `stm_init` rejects it (criterion 45). Keep the enum and the table in the same order and end the enum with a `..._COUNT` entry.
- **Doing I/O in `on_arrival`.** Arrival declares interest and deadlines. Spec 0003 makes one exception on purpose: write states that finish call the next phase's `process` function directly so pipelined bytes already in the buffer are parsed (criterion 36 of 0003).
- **Returning the current state to "stay".** That is correct and runs no hooks; returning a *different* state runs departure and arrival.
- **Using the session after a `stm_handler_*` call.** See the owner-release rule.

## Try it

- `tests/core/stm_test.c`, `initial_arrival_transition_timeout_and_close_follow_event_order`: the hook order, including `on_timeout`.
- `missing_handlers_enter_the_error_state_and_close_before_arrival_has_no_hook`: criteria 47 and 49.
- `closing_during_departure_does_not_repeat_the_hook`.
- `error_transitions_log_the_state_and_event` and `returning_the_current_state_runs_no_hooks`.
- `invalid_state_definitions_are_rejected`: criterion 45 (no states, an out-of-range `initial` or `error_state`, a misordered table).
- `terminal_arrival_can_dispose_the_owner`: the arrival hook frees the machine; run it under `make asan` to see that nothing reads it afterwards (NFR-017).

Next: [6. The resolver pool](06-resolver.md).
