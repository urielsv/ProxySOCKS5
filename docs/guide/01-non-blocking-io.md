# 1. Non-blocking I/O

## The problem

The proxy serves every **session** from one thread (NFR-001). The required load is 500 simultaneous sessions, about 1010 descriptors (ADR-0003). If any one `read`, `write`, `connect` or `accept` waits for a slow peer, every other session waits with it. That is head-of-line blocking (NFR-006), and the statement makes it a pass/fail condition: reads, writes and connection establishment must go through multiplexer subscriptions and never block (C-005). Breaking it fails the whole assignment, which is why it is article 2 of the constitution in `AGENTS.md`.

Two things follow:

1. Every descriptor is in non-blocking mode, so a call that cannot make progress returns at once with `EAGAIN` instead of sleeping.
2. Nobody calls `read` or `write` "just in case". Code subscribes to readiness with the selector (chapter 3) and does I/O only when the selector says the descriptor is ready.

## How it works

### Putting a descriptor in non-blocking mode

```c
/* src/core/selector.c */
int selector_fd_set_nio(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}
```

`F_GETFL` reads the *file status* flags and the function adds `O_NONBLOCK` to them, so flags such as `O_APPEND` survive (criterion 43). The course code used `F_GETFD`, which reads the *descriptor* flags (`FD_CLOEXEC`) and then wrote them back as status flags, losing `O_APPEND`.

Every socket gets this call: listening sockets, each accepted socket, each outgoing connection attempt, and both ends of the selector's self-pipe. On Linux an accepted socket does **not** inherit `O_NONBLOCK` from the listener (on macOS it does), so spec 0003 calls `selector_fd_set_nio` on every accepted descriptor rather than relying on the platform.

### Readiness, then one bounded operation

The pattern every handler follows:

```text
selector: "fd 7 is readable"   ->   handle_read(key)
                                       n = recv(fd, buffer_write_ptr(...), space, 0)
                                       n > 0        advance the buffer, maybe parse
                                       n == 0       peer closed its side (EOF)
                                       EAGAIN       nothing there after all: return, wait again
                                       EINTR        interrupted: return, the next poll retries
                                       other errno  real error: end the session
```

Readiness is a hint, not a promise. `poll` can report a socket readable and the following `recv` can still return `EAGAIN` (another reader got there first, a checksum failed, a spurious wake-up). Treat `EAGAIN` and `EWOULDBLOCK` as "try later", and check both names because POSIX allows them to differ.

`EINTR` means a signal arrived during the call. The handler returns and the next `poll` retries; it never loops on the spot. (The selector's own wake-pipe drain is the exception: it retries `read` on `EINTR` inside its 64 KiB budget, chapter 4.)

Each callback does a bounded amount of work, usually a single `recv` or `send`, so one busy peer cannot starve the rest (NFR-006). The same rule appears throughout the core: the wake-pipe drain stops after 64 KiB (chapter 4), a log drain writes at most `PIPE_BUF` bytes (chapter 7), and spec 0003 accepts at most 64 connections per readiness event.

### `connect` without waiting: `EINPROGRESS`

A non-blocking `connect` to a remote host almost always returns `-1` with `EINPROGRESS`: the three-way handshake has started and will finish later. The connector (spec 0003) then:

1. registers the socket with `OP_WRITE` and a per-attempt deadline (`selector_set_timeout`, NFR-008);
2. when the socket becomes writable, reads the outcome with `getsockopt(fd, SOL_SOCKET, SO_ERROR, ...)`: 0 means connected, anything else is the `connect` error (`ECONNREFUSED`, `ENETUNREACH`, ...);
3. on the deadline, records `ETIMEDOUT` and tries the next address (ADR-0018).

`EINTR` from `connect` is also "in progress": POSIX says the connection continues asynchronously.

### Partial transfers are the normal case

`send` may accept fewer bytes than you offered and `recv` may return fewer than the peer sent. A 300-byte SOCKS5 request can arrive as 1 + 299 bytes or as 300 separate bytes. Every read and write must resume where it stopped and keep unwritten data buffered (NFR-007). Two pieces make that cheap:

- **Buffers** that remember how far reading and writing got (`common/buffer`, chapter 2).
- **Parsers** that keep their position in their own state and accept input split at any byte (`common/parser`, chapter 2; NFR-003).

A writer sends from the buffer's read pointer and advances by what the kernel took:

```c
size_t n;
uint8_t *p = buffer_read_ptr(&out, &n);
ssize_t sent = send(fd, p, n, NETUTIL_SEND_FLAGS);
if (sent > 0) {
    buffer_read_adv(&out, (size_t)sent);   /* the rest waits for the next POLLOUT */
}
```

### Backpressure

The relay (spec 0003) connects two sockets through two fixed-size buffers. The interest of each side is computed from buffer state:

- read from a side while its inbound buffer has room;
- write to a side while the other side's buffer holds bytes for it.

When the destination is slow, the client-to-destination buffer fills, the client side loses `OP_READ`, the kernel's receive buffer for that socket fills, and TCP flow control slows the client. Nothing is dropped and memory stays bounded (NFR-003, NFR-007). The rejected alternative, reading anyway and growing a buffer, turns one slow peer into unbounded memory use.

### `SIGPIPE`

Writing to a socket whose peer has reset raises `SIGPIPE`, whose default action kills the process. `common/netutil` hides the platform difference (ADR-0011):

```c
/* src/common/netutil.h */
#ifdef MSG_NOSIGNAL
#define NETUTIL_SEND_FLAGS MSG_NOSIGNAL   /* Linux: per call */
#else
#define NETUTIL_SEND_FLAGS 0
#endif
int netutil_set_nosigpipe(int fd);        /* macOS: SO_NOSIGPIPE per socket */
```

With both in place, `send` on a dead connection returns `EPIPE` and the session ends normally (criterion 17). `socks5d` also ignores `SIGPIPE` process-wide, which covers pipes such as stderr (spec 0003).

## Why this design

| Option | Why not |
|---|---|
| Blocking sockets, one thread per session | Forbidden outright: NFR-001 allows only the resolver pool as extra threads, and C-005 requires multiplexing. |
| Blocking sockets with `poll` in front | `poll` says "some data", not "all of it"; a blocking `read` for the rest stalls the loop. |
| The course helpers `sock_blocking_write` / `sock_blocking_copy` | They loop until done and mishandle `EAGAIN`, `EINTR` and read errors. They are not ported; criterion 18 forbids any blocking helper in `common/` or `core/`. |
| Non-blocking descriptors, readiness subscriptions, bounded callbacks (chosen) | One thread, no locks on the I/O path, and a slow peer only slows itself. |

## Pitfalls

- **Forgetting `O_NONBLOCK` on one descriptor.** Everything works in tests with fast peers, then a stalled client freezes the server. Set it right after `socket` or `accept`, before the first `connect` or `register`.
- **Looping until `EAGAIN` inside a handler.** It is not wrong for correctness, but a fast peer can then monopolise the loop. Do one operation per callback.
- **Treating `recv` returning 0 as `EAGAIN`.** Zero is EOF. Spinning on it is a busy loop on a dead connection.
- **Passing a negative `ssize_t` to a buffer advance.** Check `n > 0` before casting to `size_t` (chapter 2).
- **Regular files.** They always poll as readable and writable and ignore `O_NONBLOCK`. That matters for logs pointed at a file (ADR-0010, chapter 7).
- **Blocking library calls.** `getaddrinfo` (chapter 6), `fprintf(stderr, ...)` (chapter 7) and `sleep` all block. None may run on the loop thread.

## Try it

- `tests/core/selector_test.c`, `nonblocking_socketpair_transfers_a_megabyte_across_iterations`: shrinks `SO_SNDBUF` to 1 KiB, sends one 8 KiB chunk per `POLLOUT` callback, and checks that at least one send was short or hit `EAGAIN` and that 1 MiB arrives intact across iterations (NFR-007).
- `tests/core/selector_test.c`, `high_descriptors_and_existing_file_flags_are_supported`: checks that `selector_fd_set_nio` keeps `O_APPEND`.
- `tests/common/netutil_test.c`, `send_returns_epipe_with_default_sigpipe_disposition`: configures the sender with `netutil_set_nosigpipe`, closes its socketpair peer and expects `EPIPE`, with `SIGPIPE` left at its default action.
- `tests/common/buffer_test.c`, `partial_reads_and_writes_resume_in_order`.

Next: [2. Buffer and parser](02-buffer-and-parser.md).
