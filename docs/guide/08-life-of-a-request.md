# 8. Life of a request

This chapter follows one **session** from start to finish: a client runs `curl --socks5-hostname proxy:1080 -U alice:secret https://example.org/`, which makes the client send the destination as a domain name. Each step names the core piece from chapters 1 to 7 that carries it, and marks what spec [0003](../specs/0003-socks5-session/design.md) adds on top. Pieces marked **(0003)** are designed but not part of the event-loop core.

![Life of one SOCKS5 CONNECT request](../diagrams/life-of-a-request.svg)

## 0. Startup

`socks5d`'s `main` **(0003)** runs, in order: `log_init` (direct mode, chapter 7); option parsing with `getopt` and the `cli_*` validators (chapter 2); `SIGPIPE` ignored; `selector_new` (chapter 3), which creates the self-pipe; `logsink_attach(selector, STDERR_FILENO)`, which switches the log to ring mode; `resolver_new`, which starts the workers with signals blocked (chapter 6); the listening sockets, each made non-blocking and registered with `OP_READ`; the `SIGINT`/`SIGTERM` handlers. Then the loop:

```c
while (signals == 0) {
    if (selector_select(selector) == SELECTOR_IO) { /* log, shut down, exit 1 */ }
}
```

The loop ends on the `signals` flag, not on a status from `selector_select`, which is the pattern chapter 3 requires.

## 1. Accept

The listener polls readable. Its `handle_read` **(0003)** accepts up to 64 connections, and for each one calls `selector_fd_set_nio` (an accepted socket is blocking on Linux, chapter 1), sets `FD_CLOEXEC` and `netutil_set_nosigpipe`. `socks5_session_new` **(0003)** allocates the session and its two 4 KiB buffers in one block (NFR-024) and registers the client descriptor with the session's `fd_handler`, whose callbacks forward to `stm_handler_*` (chapter 5). The `selector_id` it gets back is kept as `client_id`.

## 2. Handshake: hello, authentication, request

The first event runs `on_arrival(HELLO_READ)`: client `OP_READ`, and a deadline of 10 s from accept (NFR-008, ADR-0021). From here on each phase is the same loop:

1. `poll` reports the client readable; the I/O pass calls `handle_read` → `stm_handler_read` → `on_read_ready` of the current state.
2. One `recv` into `buffer_write_ptr(&rb)`, then `buffer_write_adv` (chapter 2).
3. The phase's parser **(0003)** consumes bytes one at a time. `05 01 02` might arrive as three separate reads; the parser keeps its position (NFR-003).
4. When the message is complete, the handler marshals the answer into `wb` and returns `HELLO_WRITE`. The engine runs departure and arrival; arrival sets `OP_WRITE`.
5. `POLLOUT`: one `send` from `buffer_read_ptr(&wb)`, advance by what was sent. A partial send waits for the next `POLLOUT` (NFR-007).

Hello (`05 01 02` → `05 02`), RFC 1929 authentication (`01 00` on success, FR-010) and the request (`05 01 00 03 0b example.org 01bb`) follow this pattern. The hand-written hello, auth and request parsers, the user store check and the reply codes are all **(0003)** and spec 0004.

## 3. Resolution

The request names a domain, so `REQUEST_READ` calls `resolver_submit(resolver, "example.org", 443, client_id, &job)` and returns `RESOLVING`. `RESOLVING` arrives with `OP_NOOP` (the client registration is not polled at all, chapter 3) and a 5 s resolution deadline (chapter 4). A full queue returns `RESOLVER_FULL` and the session answers `0x01` (NFR-012).

A worker pops the job, calls `getaddrinfo` without any lock held, pushes it on the completion ring and calls `selector_wake` (chapter 6). The loop wakes on the self-pipe; `drain_wake` reads the byte and calls the resolver's drain; the drain calls `selector_notify_block(client_id)`. If the client had hung up and its descriptor number had been reused, the generation would not match and the answer would be freed with a warning instead (chapter 3). Here it matches: `handle_block` → `stm_handler_block` → `on_block_ready` of `RESOLVING`, which calls `resolver_take` and now owns the `addrinfo` list.

If the deadline fires first, `on_timeout` of `RESOLVING` cancels the job and answers `0x04`; the cancelled result is freed when the worker finishes (chapter 6, FR-007).

## 4. Connection attempts

The connector **(0003)** takes the address list. For each candidate (ADR-0018: one at a time, in resolver order; ADR-0019: loopback denied by default) it opens a non-blocking socket and calls `connect`, which returns `EINPROGRESS` (chapter 1). It registers the attempt socket with `OP_WRITE` and a 5 s per-attempt deadline. When the socket polls writable, `SO_ERROR` says whether it connected; on failure or on the deadline the attempt socket is unregistered (its `handle_close` closes it exactly once) and the next candidate is tried.

## 5. Reply and relay

On success the session moves to `REPLY_WRITE` and sends `05 00 00 01 <bound address>`. Then `RELAY` **(0003)**: `rb` becomes the client-to-destination buffer and `wb` the destination-to-client buffer, so bytes the client sent early are forwarded first (FR-014). Interest on each side follows buffer state (chapter 1, backpressure). The idle deadline is 300 s; every transfer updates `last_activity_ms`, and the timeout handler re-arms for the remainder instead of touching the selector on every byte.

## 6. Teardown

The destination closes. `recv` returns 0 on the destination side; once the client buffer drains, the relay sends `shutdown(SHUT_WR)` to the client; when both directions are closed the relay is done and the session returns `DONE`. `DONE`'s arrival calls `socks5_session_end` **(0003)**: it writes the **access record** through the access-log ring (ADR-0010, spec 0004), cancels any pending job, and unregisters both descriptors. Each `handle_close` closes its descriptor and drops a reference; at zero the session frees itself, including its `struct state_machine`, which is why nothing touches the session afterwards (owner-release rule, chapter 5).

## 7. Shutdown

`SIGTERM` arrives. The handler sets `signals` and calls `selector_wake`; if `poll` was asleep it returns `EINTR` and the immediate second `poll` collects the byte (chapter 4). The loop condition ends the loop. `socks5d` stops accepting, ends every session, drains the access log for up to 2 s and detaches it, then `logsink_detach` (stderr's blocking mode is restored and the log flushes its ring and returns to direct mode, chapter 7), `resolver_destroy` (joins the workers), `selector_destroy` (closes the self-pipe and calls every remaining `handle_close` once), and exits 0 (FR-012).

## Who does what

| Step | Event-loop core (0002) | Added by later specs |
|---|---|---|
| Startup and shutdown | `selector_new`/`destroy`, `logsink_attach`/`detach`, `resolver_new`/`destroy`, `selector_wake` | `main.c`, signal handlers, listeners (0003) |
| Accept | `selector_register`, `selector_fd_set_nio`, `netutil_set_nosigpipe` | `server.c`, max-clients, `EMFILE` pause (0003) |
| Handshake | `buffer`, `stm`, interest and deadlines | hello, auth and request parsers (0003), user store (0004) |
| Resolution | resolver pool, self-pipe, `selector_notify_block` | `RESOLVING` state, reply mapping (0003) |
| Connect | non-blocking registration, per-attempt deadlines | connector, address policy (0003) |
| Relay | buffers, interest switching, idle deadline | relay, dissector seam (0003) |
| Logging | operational log ring, `logsink` | access log ring and records (0004) |

Back to the [guide index](README.md).
