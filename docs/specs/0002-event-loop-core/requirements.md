# Event-loop core

Tracking issue: #18

## Problem

Both programs (`socks5d` and `socks5ctl`) need the same foundation: bounded byte buffers, a byte-at-a-time parser engine, address formatting, POSIX option helpers, a leveled operational log, a non-blocking event loop with per-registration deadlines, a state-machine engine driven by that loop, and a way to resolve domain names without blocking it. The **course material** provides most of these as patches, but the audit (`origin/research/course-module-audit:docs/research/course-module-audit.md`) found heap overflows in the selector, an out-of-bounds read in the parser, a one-byte overflow in `sockaddr_to_human`, a linker-breaking global in `stm.h`, fd-keyed block notifications that hand one **session**'s resolution to another, a `select()` backend capped at 1024 descriptors, and blocking helpers. Specs 0003, 0004 and 0005 cannot start until `src/common/` and `src/core/` exist as one static archive with these defects fixed and tested (ADR-0017, ADR-0020).

## Requirements covered

- C-001: C11 + POSIX.1-2008, `-std=c11 -pedantic`.
- C-004: course code may be used and must be attributed.
- C-005: reads, writes and connects go through multiplexer subscriptions and never block.
- C-007: the **course material** is never built, linked or modified; our code is a derivative.
- NFR-001: one event loop; the only other threads are the resolver pool workers.
- NFR-002: no descriptor limit below `RLIMIT_NOFILE`.
- NFR-003: fixed-size buffers; parsers accept input split at any byte.
- NFR-006: one peer cannot delay another (bounded work per callback, per-registration deadlines).
- NFR-007: partial reads and writes resume where they stopped.
- NFR-008: the mechanism behind every timeout (per-registration deadline plus `handle_timeout`).
- NFR-011: no secrets in logs.
- NFR-012: bounded resolver workers and queue; a full queue is reported so the caller can reply `0x01`.
- NFR-013: input validated at the boundary (command-line values, log text).
- NFR-016: clean under ASan, UBSan and valgrind.
- NFR-017: every descriptor, buffer and resolver job released exactly once, including disconnects during resolution.
- NFR-019: POSIX `getopt`, Utility Conventions.
- NFR-020: option validation shared by both programs.
- NFR-021: leveled operational log on stderr.
- NFR-023: builds and passes on Linux and macOS.
- FR-005, FR-021: domain names resolved off the loop; resolution latency reported per job.
- FR-012: signals wake the loop through the self-pipe; the resolver shuts down by joining its workers.
- FR-016: IP literal detection without the resolver.
- FR-041: address text format used by **access records** (`ip:port`, `[ipv6]:port`, `-`).
- FR-055: the selector is shared by the **management client**.

## Behaviour

### Attribution and headers

1. Every source file derived from the **course material** (buffer, parser, netutil, cli, selector, stm, resolver and the tests ported from the course tests) MUST start with a header naming the original file under `reference/course-material/` and its author, in the ADR-0002 form, and `make lint` MUST fail when a file listed as derived lacks it (C-004, C-007, ADR-0002).
2. Every public header in `src/common/` and `src/core/` MUST compile as the first include of a translation unit under `-std=c11 -pedantic -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L` (C-001).
3. Headers in `src/common/` and `src/core/` MUST NOT define objects, and the only process-wide mutable state in these layers MUST be the log module's `static` state; two translation units including every header MUST link (C-001, audit stm finding).

### buffer

4. WHEN `buffer_init` gets a NULL data pointer or a size of 0 THE buffer MUST return false and leave the struct unusable-but-defined (all pointers NULL) (NFR-003).
5. `buffer_write_ptr` and `buffer_read_ptr` MUST report exactly the contiguous writable and readable byte counts, and the invariant `data ≤ read ≤ write ≤ limit` MUST hold after every call (NFR-003, NFR-007).
6. WHEN `buffer_write_adv` or `buffer_read_adv` is asked to advance past the available bytes THE buffer MUST return false and stay unchanged, in every build profile (NFR-007, NFR-016).
7. WHEN the last readable byte is consumed THE buffer MUST reset both pointers to `data` (NFR-003).
8. `buffer_read` MUST return false on an empty buffer without writing the output byte, and `buffer_write` MUST return false on a full buffer, so a 0x00 byte is never confused with "empty" (NFR-007).
9. `buffer_compact` MUST move unread bytes to the front and preserve them byte for byte; the buffer MUST NOT compact implicitly (NFR-007).

### parser

10. `parser_feed` MUST accept every byte value 0x00–0xFF without reading outside its class table (NFR-003, NFR-013).
11. WHEN no transition of the current state matches THE parser MUST return an event of type `PARSER_EVENT_NO_MATCH` with `n = 0` and `next = NULL`, and MUST NOT return the previous call's event (NFR-003, FR-011).
12. `parser_definition_valid` MUST reject a definition whose start state or any transition destination is out of range, any transition without `act1`, or any class condition that overlaps `PARSER_ANY` or the literal range (NFR-013).
13. A parser MUST be embeddable in a caller-owned struct and MUST NOT allocate memory (NFR-003, NFR-017).
14. Feeding a valid input whole, one byte at a time, or in random splits MUST produce the same event sequence (NFR-003).

### netutil

15. `netutil_sockaddr_format` MUST write `a.b.c.d:port` for IPv4, `[addr]:port` for IPv6 (including IPv4-mapped), and `-` for NULL or unknown families; it MUST always NUL-terminate when `size > 0`, MUST write nothing when `size == 0`, and MUST return the length the full text needs so truncation is detectable (FR-041, NFR-016).
16. `netutil_parse_ip` MUST reject IPv6 zone suffixes on all platforms. For unscoped addresses, it MUST accept exactly what `inet_pton` accepts for `AF_INET` and `AF_INET6` and fill a `sockaddr_storage` with the given port without calling the resolver (FR-016, ADR-0020).
17. `netutil_set_nosigpipe` MUST prevent `SIGPIPE` on a socket where the platform offers `SO_NOSIGPIPE`, and `NETUTIL_SEND_FLAGS` MUST carry `MSG_NOSIGNAL` where the platform defines it, so writing to a reset socket returns `EPIPE` instead of killing the process (NFR-023, ADR-0011).
18. `src/common/` and `src/core/` MUST NOT contain a blocking read, write, send or recv helper (C-005).

### cli

19. `cli_parse_port` MUST accept only decimal digits with a value of 1–65535 and reject empty strings, signs, whitespace, trailing characters, 0 and overflow, independent of any earlier `errno` value (NFR-013, NFR-019).
20. `cli_parse_uint` MUST apply the same rules with a caller-given inclusive range (NFR-013).
21. `cli_parse_credentials` MUST split `user:pass` at the first `:`, copy both parts into fixed-size fields without modifying `argv`, and reject an empty or over-255-byte username or password and a username with bytes outside 0x21–0x7E or containing `:` (NFR-013, FR-010).
22. No cli function MUST call `exit`, print, or keep pointers into its arguments; every failure MUST be returned as a `cli_status` with a fixed message from `cli_strerror` (NFR-019, NFR-020).

### log

23. `log_emit` MUST write one line `<UTC ISO 8601 with milliseconds> <program> <level>: <message>` to the configured descriptor only when the level is enabled, with levels `error`, `warn`, `info`, `debug` (NFR-021).
24. `log_level_parse` MUST accept exactly `error`, `warn`, `info` and `debug`, and `log_set_level` MUST take effect for the next call (NFR-021, s5mp-v1 §6 `log-level`).
25. THE log MUST replace bytes below 0x20 and 0x7F in the formatted message with `?` and truncate lines to 512 bytes ending in `...`, so peer-supplied text cannot forge lines (NFR-013, NFR-011).
26. WHILE attached to the selector THE log MUST append whole lines to a fixed 16 KiB ring, MUST NOT call `write` from `log_emit`, MUST drop lines that do not fit and MUST report the number dropped in the next line that fits (C-005, NFR-021, ADR-0010).
27. `log_drain` MUST write at most `PIPE_BUF` bytes per call, keep unwritten bytes, and treat `EAGAIN` and `EINTR` as "try again" (NFR-007).
28. WHILE detached (before the loop starts and after it ends) THE log MUST write each line with a single `write` call, retrying only on `EINTR` (NFR-021).

### selector

29. THE selector MUST multiplex with `poll()` and MUST accept descriptor values up to the process `RLIMIT_NOFILE`, growing its tables as needed (NFR-002, ADR-0003).
30. WHEN `selector_register` gets a descriptor equal to or above the current table capacity THE selector MUST grow the table before writing to it; WHEN growth fails it MUST return `SELECTOR_ENOMEM` and leave existing registrations intact (NFR-002, NFR-016).
31. `selector_unregister_fd`, `selector_set_interest`, `selector_set_timeout` MUST return `SELECTOR_IARGS` for a negative descriptor and `SELECTOR_NOTREG` for one that is out of range or not registered, without touching memory outside the tables (NFR-016).
32. WHEN `selector_register` gets a descriptor that is already registered THE selector MUST return `SELECTOR_FDINUSE`; WHEN the interest includes `OP_READ` or `OP_WRITE` without the matching handler, or a later `selector_set_interest` does so, it MUST return `SELECTOR_IARGS` (NFR-016).
33. Each registration MUST get a `selector_id` (descriptor plus generation); the generation of a descriptor's slot MUST change on every unregister, and every id-based call MUST return `SELECTOR_STALE` for an old generation (NFR-017, ADR-0004).
34. WHEN a handler unregisters its own or another descriptor, registers a new one, or causes the tables to grow during dispatch THE selector MUST NOT dispatch any further event of the old registration in that iteration, and MUST NOT dispatch events of the current `poll` to a registration created after it (NFR-017).
35. WHEN `poll` reports `POLLERR` or `POLLHUP` THE selector MUST call `handle_read` if the interest includes `OP_READ`, else `handle_write` if it includes `OP_WRITE`; a registration with `OP_NOOP` MUST NOT be polled (no busy loop on hang-up) (NFR-007, NFR-006).
36. WHEN `poll` reports `POLLNVAL` THE selector MUST log an error and unregister that registration (calling `handle_close`), and MUST keep serving every other registration (NFR-006).
37. WHEN `poll` fails with `EINTR` THE selector MUST poll once more with a zero timeout and dispatch what is ready, so a signal's wake runs in the same call (criterion 41); WHEN that poll also fails with `EINTR` it MUST return `SELECTOR_SUCCESS` without dispatching; any other `poll` failure MUST return `SELECTOR_IO` (NFR-007).
38. `selector_unregister_fd` MUST call `handle_close` exactly once per registration, and `selector_destroy` MUST do so for every remaining registration, including registrations unregistered from inside another `handle_close`; the selector MUST NOT close caller descriptors (NFR-017).
39. `selector_set_timeout(s, fd, ms)` MUST set a one-shot deadline `ms` milliseconds after the monotonic clock reading taken by the call, and 0 MUST clear it; a deadline MUST be rejected with `SELECTOR_IARGS` when the handler has no `handle_timeout` (NFR-008).
40. WHEN a registration's deadline has passed THE selector MUST clear it and call `handle_timeout` once in that iteration, also for `OP_NOOP` registrations; the `poll` timeout MUST be the time to the nearest deadline, or infinite when there is none (NFR-008, ADR-0017, ADR-0021).
41. `selector_wake` MUST be callable from any thread and from a signal handler, MUST NOT block (a full self-pipe means a wake-up is already pending), and MUST make a sleeping `selector_select` return after running the wake handler set with `selector_set_wake_handler`, in the same call also when the wake comes from a signal handler that interrupts `poll` (ADR-0003, FR-012).
42. `selector_notify_block(s, id)` MUST run on the loop thread, call `handle_block` of the registration only when its generation matches, and return `SELECTOR_STALE` otherwise (NFR-017, ADR-0004).
43. `selector_fd_set_nio` MUST add `O_NONBLOCK` to the descriptor's existing file status flags (`F_GETFL`/`F_SETFL`) (C-005).
44. A single `selector_select` MUST dispatch each ready registration at most once per event kind (NFR-006).

### stm

45. `stm_init` MUST return false when `states_count` is 0, `initial` or `error_state` is out of range, or `states[i].state != i` for some `i`; the last state MUST be allowed as initial (audit stm finding).
46. THE state machine MUST run `on_arrival` of the initial state before the first event handler, and on every transition run `on_departure` of the old state then `on_arrival` of the new one (NFR-017).
47. WHEN a handler returns an out-of-range state, or an event arrives for a state without a handler for it, THE state machine MUST log an error and move to `error_state`, in every build profile, without `abort()` (NFR-006).
48. `stm_handler_timeout` MUST dispatch the selector's `handle_timeout` to the current state's `on_timeout`, under the same rules as the other events (NFR-008, ADR-0021).
49. `stm_handler_close` MUST run `on_departure` of the current state exactly once; later calls of any `stm_handler_*` MUST do nothing (NFR-017).

### resolver

50. `resolver_new` MUST start exactly `workers` threads with every signal blocked and preallocate `workers + queue_capacity` job slots; it MUST NOT allocate per job afterwards (NFR-001, NFR-012).
51. WHEN `resolver_submit` finds the queue or the slots full THE resolver MUST return `RESOLVER_FULL` immediately (the caller replies `0x01`); WHEN the host is empty or longer than 255 bytes it MUST return `RESOLVER_IARGS` (NFR-012, NFR-013).
52. A worker MUST call the configured lookup function (`getaddrinfo` by default) with `AF_UNSPEC`, `SOCK_STREAM` and `AI_NUMERICSERV`, store the result in the job, queue the job for completion in FIFO order and call `selector_wake` (ADR-0004, FR-005).
53. On the loop thread, the wake handler MUST drain the completion queue without holding the lock while it calls `selector_notify_block` for each job that is not cancelled, and MUST free (with `freeaddrinfo`) each cancelled job's result (ADR-0004, NFR-017).
54. `resolver_take` MUST hand the `addrinfo` list, the `getaddrinfo` error and the submit-to-completion latency in milliseconds to the caller exactly once; WHEN `handle_block` returns without taking the result THE resolver MUST free it (FR-021, NFR-017).
55. `resolver_cancel` MUST remove a queued job at once, mark a running or completed job so its result is freed and never delivered, and return `RESOLVER_STALE` for an unknown or already finished job id (NFR-017, ADR-0004).
56. WHEN the owner registration is gone and `selector_notify_block` returns `SELECTOR_STALE` THE resolver MUST free the result and log a warning (NFR-017).
57. `resolver_destroy` MUST stop accepting jobs, join every worker, free every job in every state and never call `handle_block` (FR-012, NFR-017).
58. The resolver MUST run clean under ThreadSanitizer through its unit tests (NFR-016, ADR-0004).

### logsink

59. WHILE the log has pending lines THE logsink registration MUST have `OP_WRITE` interest, and `OP_NOOP` otherwise; WHEN `log_drain` reports an error THE logsink MUST detach the log back to direct mode and unregister (C-005, NFR-021).

## Edge cases

Each defect from the course-module audit becomes a red test first (audit "cross-cutting recommendations").

| Edge case | Source | Covered by |
|---|---|---|
| Including `buffer.h` first fails on missing `uint8_t` | audit buffer | 2 |
| `buffer_*_adv` past the end corrupts the buffer under `NDEBUG`; a `-1` from `recv` passed in is swallowed | audit buffer | 6 (`size_t` parameter, release-profile test) |
| `buffer_read` returns 0 on empty; `buffer_write` drops a byte on full | audit buffer | 8 |
| Free space at the front unusable until compaction | audit buffer | 9, documented in header |
| `buffer_init(b, 0, NULL)` is `NULL + 0` | audit buffer | 4 |
| Compaction at every boundary: empty, full, read at limit, one byte left | audit buffer | 9, `buffer_test` table |
| Class table of 255 entries read at index 255 | audit parser #2 | 10, test feeds all 256 bytes under ASan |
| Unmatched byte returns the previous event | audit parser | 11 |
| `ANY` is a `static const` used in initialisers | audit parser | 12 (`PARSER_ANY` is an enum constant) |
| Out-of-range state, NULL `act1`, NULL definition | audit parser | 12 |
| One heap allocation per parser per session | audit parser | 13 |
| `strncat(buff, ":", buffsize)` overflows by one byte | audit netutils #4 | 15, test with sizes 0 through full length + 1 |
| `strncpy(buff, "null", n)` leaves no terminator for `n ≤ 4`; `buffsize == 0` writes `buff[SIZE_MAX]` | audit netutils | 15 |
| IPv6 port indistinguishable from address | audit netutils | 15 (brackets) |
| `sock_blocking_write`/`sock_blocking_copy` block, mishandle `EAGAIN`, `EINTR`, empty buffers and read errors | audit netutils | 18 (not ported) |
| `MSG_NOSIGNAL` versus `SO_NOSIGPIPE` | audit netutils, ADR-0011 | 17, socketpair test writes after peer close |
| IPv6 literal with zone (`fe80::1%en0`), `1.2.3` shorthand, leading zeros | FR-016 | 16 (zone suffixes are always rejected; other literals follow `inet_pton`) |
| Stale `ERANGE` rejects a valid port; port 0 accepted; message says 65536 | audit args | 19 |
| Empty, over-long, control-character or space-containing usernames; password containing `:` | audit args, NFR-013 | 21 |
| Parser `exit()`s and writes into `argv` | audit args | 21, 22 |
| `getopt_long` is not POSIX | audit args | 22, NFR-019 (programs use `getopt` only) |
| Peer-controlled text with `\n` or ESC in a log message | NFR-013 | 25 |
| Blocking `fprintf(stderr)` from the event loop | audit selector | 26, 27 |
| stderr is a full pipe; stderr closed (`EBADF`, `EPIPE`) | NFR-021 | 27, 59 |
| `ufd > fd_size` growth check; `selector_new(0)` then register fd 2 | audit selector #1 | 30 |
| `selector_set_interest(s, 900, …)` on a fresh selector | audit selector #1 | 31 |
| Stale `item` pointer after `realloc` during dispatch | audit selector | 34, test accepts into an fd above capacity from a read handler |
| Handler closes fd *k* and the next accept reuses *k* in the same iteration | audit selector | 34 |
| Fd-keyed `notify_block` delivers an old resolution to a new session | audit selector #3 | 33, 42, 56 |
| `handle_block` called with the mutex held and never NULL-checked | audit selector | 32, 53 |
| `POLLHUP` on a registration with no interest spins the loop | `poll` semantics | 35 |
| `POLLNVAL` (descriptor closed without unregister) | audit selector (`EBADF` kills the server) | 36 |
| One `EBADF` ends the whole server | audit selector | 36, 37 |
| `assert`-only checks for missing handlers drop events under `NDEBUG` | audit selector | 32 |
| `F_GETFD` used where `F_GETFL` is needed | audit selector | 43, test keeps `O_APPEND` |
| `selector_destroy` re-entered from `handle_close`; failed `selector_new` leaks | audit selector | 38, failure-injection test on `selector_new` |
| `pselect` with an empty mask; `sigprocmask` in a threaded process; `pthread_kill` to a zero thread id; `<sys/signal.h>` | audit selector | 41 (self-pipe, no signals in the selector) |
| Global `conf`; `volatile pthread_t` race | audit selector | 3, 41 |
| LIFO completion order; `malloc` per notification | audit selector | 50, 52 |
| Deadline due at the same iteration as I/O that re-arms it | ADR-0021 | 40, test re-arms from `handle_read` |
| Deadline on a `RESOLVING`-style registration with `OP_NOOP` | ADR-0021 | 40 |
| More than 1024 descriptors | ADR-0003, NFR-002 | 29, test raises the soft limit to 2048 or skips with a message when the hard limit is lower |
| Partial writes on a socketpair with a tiny `SO_SNDBUF` | NFR-007 | 44, selector test drives a writer to `EAGAIN` and resumes |
| `stm.h` global `key` breaks linking | audit stm #5 | 3, two test TUs include `stm.h` |
| `max_state` count versus index; last state as initial | audit stm | 45 |
| `stm_handler_close` runs `on_departure` twice | audit stm | 49 |
| `abort()` on invalid transition | audit stm | 47 |
| Session closed before its first event | audit stm | 46, 49 (neither hook runs) |
| Client disconnects while its name resolves (job queued, running, completed-not-drained) | ADR-0004, NFR-017 | 55, one test per job state |
| Queue full under a burst of resolutions | NFR-012 | 51 |
| A name that never resolves holds a worker | ADR-0004 | 57 (destroy waits for the worker); the 5 s deadline belongs to the session (0003) |
| Shutdown while jobs are queued and running | FR-012 | 57 |
| `SIGINT` delivered to a worker thread | audit selector signal findings | 50 |

## Out of scope

- `parser_utils` (case-insensitive keyword matcher): needed by the POP3 **dissector** in D2 (FR-060); fixed when first used, as the audit recommends.
- Option tables, usage text and `-h`/`-v` behaviour of each program: 0003 (`socks5d`) and 0005 (`socks5ctl`) own them on top of the cli helpers, so the option set can change when BR-010 is answered.
- Session states, per-phase deadline values, reply mapping and the connector: 0003.
- Exposing resolver workers and queue length as **settings**: they are `resolver_new` parameters in D1; making them runtime **settings** needs an S5MP change.
- The **access log** ring and its record formatter: 0004 (ADR-0010). Only the address text format lives here.
- epoll and kqueue backends: `docs/extensions.md` (ADR-0003).
