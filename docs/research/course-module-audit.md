# Course module audit: keep, fix or replace

Answers issue #4 (parent #3, blocks #7). For each module in `reference/course-material/` this note gives its interface, its defects, where it conflicts with ADR-0003 (poll + self-pipe), ADR-0004 (bounded resolver pool) and ADR-0010 (access-log ring buffer), and a verdict for our rewrite under `src/` (ADR-0002, C-004, C-007).

Requirements in scope: C-004, C-005, C-007, NFR-003, NFR-007, NFR-017.

## Verdicts

| Module | Verdict | One-line reason |
|---|---|---|
| `tests.h` (0001) | **Drop** | One macro that no test includes; every file redefines `N(x)` locally. |
| `buffer` (0003) | **Keep, small fixes** | Sound read/write-pointer design that fits NFR-003/NFR-007; the header is not self-contained and a few contracts are only `assert`s. |
| `netutils` (0004) | **Fix `sockaddr_to_human`, drop the rest** | The formatter overflows its buffer by one byte; both `sock_blocking_*` helpers block and so violate C-005. |
| `parser` (0005) | **Fix** | Good byte-at-a-time engine (satisfies NFR-003 split input), but has an out-of-bounds read on byte `0xFF` and returns a stale event when no transition matches. |
| `parser_utils` (0006) | **Fix (low priority, D2)** | Useful for case-insensitive POP3 keywords; has `ctype` UB, an uninitialised return and a NULL dereference on the allocation-failure path. |
| `selector` (0007) | **Replace the implementation, keep the API shape** | `pselect`/`fd_set` with a 1024-descriptor cap, signal wake-up, fd-keyed block notifications and two heap overflows. ADR-0003 and ADR-0004 already replace these parts. |
| `stm` (0008) | **Keep, fix** | Small and fits the selector events; the header defines a global variable that breaks linking, and `stm_init` rejects the last state as initial. |
| `args` | **Replace (keep the option set)** | Uses non-POSIX `getopt_long`, `exit()`s from the parser, accepts port 0, validates no lengths or character sets (NFR-013), ships placeholder text. |
| `example/main.c` | **Replace (keep the flow)** | IPv4-only, backlog 20, non-atomic signal flag with `printf` in the handler, exits with status 1 on a clean shutdown (FR-012). |
| `example/socks5nio.c` | **Replace (keep the patterns)** | Partial file; the visible code has session-killing `EAGAIN` handling, a missing `0xFF` reply (FR-009), `abort()` on cleanup paths and pool leaks. |

## Five most important findings

1. **Heap overflow in `selector_register`** (`0007:405`). The growth check is `ufd > s->fd_size`; it must be `>=`. Registering `fd == fd_size` writes past `s->fds`. `selector_unregister_fd` and `selector_set_interest` (`0007:444`, `0007:478`) index `s->fds + fd` after checking only `fd < FD_SETSIZE`, never `fd < fd_size`. Both reproduced under AddressSanitizer (see Method). `example/main.c:115` hides this by allocating 1025 slots up front.
2. **The parser reads out of bounds on byte `0xFF`** (`0005:114`, `0005:80`). `parser_no_classes()` returns a 255-element array and `parser_feed` indexes it with any `uint8_t`. Any SOCKS client can send `0xFF` (for example as the method list or a port byte). Reproduced under AddressSanitizer.
3. **Block notifications are keyed by descriptor number** (`0007:549`, `0007:577`). If a session closes while its resolution runs and a new session reuses the descriptor, the new session receives the old result. Together with one detached thread per lookup, this is the use-after-free race ADR-0004 describes. `handle_block` is called while holding the mutex and is never checked for NULL (`0007:545`, `0007:553`).
4. **`sockaddr_to_human` overflows by one byte** (`0004:71`). `strncat(buff, ":", buffsize)` treats `buffsize` as the room left. When the address text already fills the buffer, it writes ':' and NUL past the end. Reproduced under AddressSanitizer with a 5-byte buffer. The course test at `0004:201` uses a 50-byte array, so it passes anyway. This function will format every access record (FR-041), so the rewrite must get it right.
5. **`stm.h` defines a global variable** (`0008:183`: `struct selector_key *key;`). Every translation unit that includes `stm.h` gets its own definition of `key`. With GCC ≥ 10 and current Clang (`-fno-common` by default), linking two such files fails with "multiple definition of `key`" (reproduced with GCC 14 and Apple Clang 21). The line also hides a second problem: it is the only file-scope declaration of `struct selector_key` in the header.

## Method and notation

- Primary sources: the statement `20262-r0.txt`, the patch series `parches/0001…0008`, `example/main.c`, `example/socks5nio.c`, `args/args.{c,h}`. Nothing in `reference/` was modified.
- The patches were applied with `git apply` in a scratch repository outside the project (`/tmp/cm`). All seven apply cleanly to an empty tree, and none modifies a file created by another.
- Citations `000N:L` mean line `L` of `reference/course-material/parches/000N-*.patch`. Citations to the other files use their path, for example `example/main.c:30`.
- Findings marked **(reproduced)** were confirmed by compiling the patched sources and running small probe programs, with `-std=c11 -pedantic -Wall -Wextra` and `-fsanitize=address,undefined` on Apple Clang 21 (macOS), and with GCC 14 (`gcc:14` Docker image, Linux). The probes were scratch files and are not committed.

---

## tests.h (patch 0001)

**Interface.** A header with one macro, `N(x)`, that counts the elements of an array (`0001:25`).

**Defects and edge cases.**
- `sizeof(x[0])` does not parenthesise `x` (`0001:25`). `N(a + 1)` expands to `a + 1[0]`. The local copies in other files write `(x)[0]` (for example `0004:37`).
- Silently wrong when given a pointer instead of an array (it returns `sizeof(ptr)/sizeof(*ptr)`).
- The include guard is `TEST_H_…` while the file is `tests.h`. No file in the series includes it: `buffer_test.c`, `netutils.c`, `parser_test.c`, `selector.c` and `stm.c` each define their own `N` (`0003:295`, `0004:37`, `0005:274`, `0007:77`, `0008:45`).
- The commit says the file holds "helpers for testing", but it does not depend on `check`. ADR-0002's table attributes the `check` dependency to `tests.h`; the dependency actually comes from every `*_test.c`.

**ADR conflicts.** None.

**Verdict: drop.** If we need an array-length macro, define it once, with `(x)[0]`, in a shared utility header, and use it from every module.

## buffer (patch 0003)

**Interface.** A caller-owned linear byte buffer (`buffer_init(b, n, data)`, no heap) with read and write pointers. It exposes contiguous regions for direct I/O: `buffer_write_ptr`/`buffer_write_adv` before and after `recv`, `buffer_read_ptr`/`buffer_read_adv` before and after `send`. It also offers byte helpers `buffer_read`/`buffer_write`, `buffer_compact` (memmove unread bytes to the front) and `buffer_reset`. The invariant is `data ≤ read ≤ write ≤ limit`. `buffer_read_adv` resets both pointers when the buffer empties (`0003:89`).

**Defects and edge cases.**
- **The header is not self-contained (reproduced).** `buffer.h` uses `uint8_t` but includes only `<stdbool.h>` and `<unistd.h>` (`0003:138`, `0003:219`). A file that includes `buffer.h` first fails with "unknown type name 'uint8_t'" on GCC 14. It works in `buffer.c` only because `<stdint.h>` comes first there.
- **Contracts enforced only by `assert`.** `buffer_write_adv`/`buffer_read_adv` (`0003:73-92`) ignore negative counts and check overruns with `assert`. With `NDEBUG` (our release profile), a caller that advances too far corrupts the invariant silently. The `bytes > -1` test (`0003:75`, `0003:83`) also swallows a `recv` result of `-1` passed straight in, which hides caller bugs. The rewrite should take `size_t` and treat overruns as programming errors in every profile.
- **`buffer_read` returns 0 on an empty buffer** (`0003:101`), which a caller cannot tell apart from a real 0x00 byte, and SOCKS fields are often 0. `buffer_write` drops the byte silently when the buffer is full. Callers must check `buffer_can_read`/`buffer_can_write` first, or the rewrite should report the condition.
- **No automatic compaction on write.** `buffer_write_ptr` only reports space up to `limit`. While unread bytes sit in the middle, the free space at the front is unusable until someone calls `buffer_compact`. This is the right design for zero-copy I/O but must be documented, or the relay will see "full" buffers that are not.
- `buffer_init(b, 0, NULL)` computes `NULL + 0`, which is undefined in C11. This is minor; the rewrite should reject NULL.
- The `inline` definitions in `buffer.c` (`0003:35`, `0003:81`, `0003:106`) with plain declarations in the header produce ordinary external definitions. That is legal but gives no inlining across translation units. Either use plain functions or `static inline` in the header.
- The diagram comment says `W=4` after the second write (`0003:197`); it should be `W=6`.
- Test fragility: `memcpy(ptr, third_write, …)` (`0003:363`) writes through a pointer that came from `buffer_read_ptr` before `buffer_compact` (`0003:354`). It is correct only because the old read position happens to equal the new write position.

**Partial I/O and errno.** The module does no I/O, so it is neutral. It does supply the pieces NFR-007 needs: resume from the stored pointer, keep unwritten bytes, and detect "cannot write" to drive backpressure.

**Thread safety.** None and none needed: each session owns its buffers and only the selector thread touches them.

**ADR conflicts.** None with ADR-0003 or ADR-0004. ADR-0010's ring buffer is a different structure (it wraps around, drops the oldest records, and must stay queryable for FR-043). `buffer` should not be stretched to cover it. It can still serve as the per-chunk staging area for the drain.

**Verdict: keep, small fixes.** Make the header self-contained, enforce the contracts in all profiles, define what happens on empty reads and full writes, fix the docs, and add unit tests for compaction at every boundary.

## netutils (patch 0004)

**Interface.**
- `sockaddr_to_human(buff, size, addr)` formats an IPv4 or IPv6 socket address as `ip:port`.
- `sock_blocking_write(fd, buffer*)` sends a whole buffer with blocking `send`.
- `sock_blocking_copy(src, dst)` copies a stream until EOF with blocking `recv`/`send`.
- `SOCKADDR_TO_HUMAN_MIN` = `INET6_ADDRSTRLEN + 5 + 1` (`0004:141`).

**Defects and edge cases.**
- **One-byte overflow (reproduced).** `strncat(buff, ":", buffsize)` (`0004:71`). The third argument of `strncat` is the maximum number of characters to append, not the destination size. When `strlen(buff) == buffsize - 1`, which is exactly what the truncation paths produce, ':' and NUL land past the end of the buffer. ASan reports `WRITE of size 2` at `netutils.c:45` for both an IPv6 address and an unknown family with `buffsize = 5`. The course test `0004:201` asserts the truncated output on a 50-byte array, so the overflow goes unseen.
- `strncpy(buff, "null", buffsize)` returns without terminating the string when `buffsize ≤ 4` (`0004:43`). The "unknown" branch has the same problem, and the `strncat` that follows then reads an unterminated string.
- With `buffsize == 0`, `buff[buffsize - 1]` writes to `buff[SIZE_MAX]`.
- IPv6 output is `ffff:…:ffff:9090`, so the port cannot be told apart from the address. FR-041 access records and management replies should use `[addr]:port` for IPv6.
- **`sock_blocking_write`** (`0004:84-101`):
  - It blocks by design (`0004:92`), which violates C-005 and NFR-007 on any socket the selector owns.
  - On a non-blocking socket, `EAGAIN` is returned as an error.
  - `EINTR` is not retried; the retry is commented out at `0004:95`.
  - The `do … while` sends even when the buffer is empty. `send(…, 0, …)` returns 0, and the function then returns a stale `errno` (`0004:96`).
- **`sock_blocking_copy`** (`0004:105-125`) blocks as well. A `recv` error ends the loop with `ret = 0`, so read errors are reported as success. It uses a 4 KiB stack buffer (`0004:107`).
- `MSG_NOSIGNAL` (`0004:92`, `0004:113`) is the right flag on Linux. ADR-0011 already plans to hide the macOS difference (`SO_NOSIGPIPE`) in one module.

**Thread safety.** `sockaddr_to_human` is reentrant (it writes into the caller's buffer). The blocking helpers have no shared state.

**ADR conflicts.** ADR-0010: the formatter feeds the access-record client and connected-address fields, so its output format and its truncation behaviour are part of the record format. The blocking helpers conflict with ADR-0003's premise that every socket goes through the selector.

**Verdict: fix `sockaddr_to_human`, drop the rest.** Rewrite it with a single `snprintf` per branch that always NUL-terminates, brackets IPv6, and returns a truncation indicator. Delete `sock_blocking_write`/`sock_blocking_copy`; the relay writes from `buffer` under `OP_WRITE` interest instead.

## parser (patch 0005)

**Interface.** A table-driven byte-at-a-time state machine. The user declares states, each an array of transitions `{when, dest, act1, act2}`. `when` is a literal byte (≤ 0xFF), a class bitmask (> 0xFF, tested against `classes[c]`), or `ANY`. `parser_feed(p, c)` runs the first matching transition's actions and returns an event (`type`, up to 3 data bytes, an optional `next` event). The parser lives on the heap (`parser_init`/`parser_destroy`) and also offers `parser_reset` and `parser_no_classes()`.

**Defects and edge cases.**
- **Out-of-bounds read on `0xFF` (reproduced).** `static const unsigned classes[0xFF]` has 255 elements (`0005:114`), and `p->classes[c]` reads index 255 (`0005:80`). ASan reports a global-buffer-overflow. The header says `classes` has 256 elements (`0005:189`), but the provided table does not.
- **Stale event when nothing matches (reproduced).** Only `e1.next`/`e2.next` are reset (`0005:82`). If no transition matches, the previous call's `type` and `data` come back unchanged. In a probe, feeding 'a' then an unmatched 'z' returned the event for 'a' twice. Callers cannot detect "no transition". The rewrite must emit an explicit "no match" event, or require every state to end with `ANY`.
- `ANY` is a `static const unsigned` in a header (`0005:171`) and is used in static initialisers. A `const` object is not an integer constant expression in ISO C11 (6.6), so this relies on a compiler extension. GCC 14 and Clang 21 accept it silently under `-pedantic`, but it is not portable. Use an `enum` constant or a `#define`.
- There is no validation: `p->state` indexes `states[]` and `states_n[]` without a bound (`0005:84`), `states_count` is never read, `act1` is called without a NULL check (`0005:101`), and `parser_init` dereferences `def` without checking it (`0005:68`).
- The class encoding needs class bits above `0xFF`. This is not documented, and the final `else` branch (`0005:96-97`) is unreachable.
- The heap allocation per parser (`0005:63`) means one `malloc` per session per parser. The struct is small and could be embedded in the session to keep memory bounded and avoid allocation failures mid-handshake.
- The test suite is named "parser_utils" (`0005:315`), a copy-paste slip.

**Partial I/O.** This is the module's strength. Feeding one byte at a time makes every SOCKS message parse correctly at any split point (NFR-003). Our protocol parsers (method negotiation, RFC 1929, request) should keep this property and test it with byte-by-byte delivery (ADR-0012 conformance tests).

**Thread safety.** Per-instance state only; `parser_no_classes` returns shared read-only data.

**ADR conflicts.** None.

**Verdict: fix.** Size the class table to 256, define the no-match behaviour, make `ANY` a constant expression, validate definitions once at init, allow embedding (`parser_init_in(struct parser *, …)`), and test every state with every byte value.

## parser_utils (patch 0006)

**Interface.** `parser_utils_strcmpi(s)` builds, on the heap, a `parser_definition` that matches `s` case-insensitively and emits `MAYEQ`/`EQ`/`NEQ` events. `parser_utils_strcmpi_destroy` frees it, and `parser_utils_strcmpi_event` names an event type. `src/foo.dot` is a Graphviz sketch of the "foo" machine.

**Defects and edge cases.**
- `tolower(s[i])`/`toupper(s[i])` with a plain `char` (`0006:157`, `0006:160`). Bytes ≥ 0x80 are negative on signed-`char` platforms, which is UB for `<ctype.h>`. Cast to `unsigned char`.
- `parser_utils_strcmpi_event` has a `switch` without `default` (`0006:65`). An out-of-range value returns an uninitialised pointer (`0006:76`).
- **NULL dereference on the failure path.** When allocation fails the function returns `states = NULL`, `states_count = 0` (`0006:143`). `parser_utils_strcmpi_destroy` then reads `p->states[0]` (`0006:195`), and a `parser_init` on that definition crashes on the first `parser_feed`.
- The empty string makes state 0 the EQ state, so the empty input never reports EQ. This is an edge case to define.
- There are three `calloc`s per definition (`0006:132-134`). That is acceptable for definitions built once at startup, but it should not happen per session.

**Thread safety.** Definitions are read-only after construction and can be shared.

**ADR conflicts.** None.

**Verdict: fix, low priority.** It is useful for the D2 POP3 dissector (`USER`/`PASS`, FR-060) and possibly for management-protocol keywords. Fix the UB and the failure path when it is first needed.

## selector (patch 0007)

**Interface.**
- `selector_init(conf)`: process-wide; sets the wake-up signal and the select timeout.
- `selector_new(n)` / `selector_destroy`.
- `selector_register(s, fd, handler, interest, data)` / `selector_unregister_fd` (calls `handle_close`).
- `selector_set_interest[_key]`.
- `selector_select(s)`: one `pselect` iteration plus dispatch.
- `selector_notify_block(s, fd)`: thread-safe; queues a completion and signals the selector thread, which later calls `handle_block`.
- `selector_fd_set_nio(fd)`.
- Handlers are `struct fd_handler {handle_read, handle_write, handle_block, handle_close}` and receive a `selector_key {s, fd, data}`. Interests are `OP_NOOP`, `OP_READ`, `OP_WRITE`.

**Defects, UB and edge cases.**
- **Heap overflows (reproduced).** `if(ufd > s->fd_size)` should be `>=` (`0007:405`). `selector_new(0)` followed by `selector_register(s, 2, …)` overflows, and ASan reports a heap-buffer-overflow. `selector_unregister_fd` and `selector_set_interest` check only `INVALID_FD` (`0007:389`), which is `fd < FD_SETSIZE`, and then index `s->fds + fd` (`0007:444`, `0007:478`). `selector_set_interest(s, 900, …)` on a fresh selector overflows (reproduced).
- **Stale `item` pointer during dispatch** (`0007:514`, `0007:528`). `handle_iteration` takes `item = s->fds + i`, calls `handle_read`, then reads `item->interest` and `item->handler` for the write check. If `handle_read` registers a new descriptor that triggers `realloc` (an accept of an fd ≥ `fd_size`), `item` points into freed memory. The bug is latent with `selector_new(1024)`, but it is real.
- **Descriptor reuse within an iteration.** If a handler closes fd *k* and an accept in the same iteration reuses *k*, the new owner receives the old readiness bits from `slave_r`/`slave_w`. This is harmless only because every handler treats `EAGAIN` as "try later", which the example does not do (see socks5nio).
- **`selector_fd_set_nio` reads the wrong flags** (`0007:640`). It uses `F_GETFD` (descriptor flags, i.e. `FD_CLOEXEC`) and then sets `F_SETFL` with those bits plus `O_NONBLOCK` (`0007:644`). Existing file-status flags such as `O_APPEND` are lost. It should use `F_GETFL`.
- **The `EBADF` diagnostic loop** stops at `i < s->max_fd` (`0007:613`), so it never checks the highest descriptor. It also prints with blocking `fprintf(stderr, …)` from inside the event loop (`0007:616`).
- **Error and hang-up conditions** are folded into "readable" by `select`. There is no separate error callback, and `assert`-only checks for a missing handler (`0007:521`, `0007:530`) vanish under `NDEBUG`, which silently drops events.
- **The timeout** is one global value copied at `selector_new` (`0007:351`). There is no per-descriptor timer, so the handshake, connect, resolution and idle timeouts (NFR-008) need a mechanism the selector does not provide.
- **Lifecycle.**
  - `pthread_mutex_init`'s return value is not checked (`0007:355`).
  - `selector_destroy` destroys the mutex and frees pending jobs only when `s->fds != NULL` (`0007:368`, `0007:374`), so a failed `selector_new` leaks them.
  - `selector_close` restores nothing.
  - `selector_destroy` runs every registered `handle_close`, so a handler that unregisters other descriptors re-enters `selector_unregister_fd` during the loop at `0007:371`.
- **Signal and thread defects.**
  - `#include <sys/signal.h>` (`0007:74`) is not a POSIX header. On macOS under `-std=c11 -D_POSIX_C_SOURCE=200809L` the file does not compile: `sigemptyset`, `sigaction`, `sigprocmask` and `pthread_kill` are undeclared (reproduced). It compiles on glibc.
  - `sigprocmask` (`0007:134`) has unspecified behaviour in a multi-threaded process; `pthread_sigmask` is the correct call.
  - `pselect` is passed an *empty* mask (`0007:147`), so it unblocks every signal, not only the wake-up signal.
  - `struct selector_init conf;` is a non-static global named `conf` (`0007:114`). It collides with any other `conf` symbol and is filled by `memcpy` into a struct with a `const int signal` member (`0007:119`, `0007:725`).
  - `volatile pthread_t selector_thread` (`0007:209`) is written by the selector thread and read by workers without synchronisation. That is a data race under the C11 memory model, and `volatile` does not fix it.
  - If a worker calls `selector_notify_block` before the first `selector_select`, `pthread_kill` targets a zeroed `pthread_t` (`0007:586`), which is undefined. The return value of `pthread_kill` is ignored.
- **Block notifications.**
  - A `malloc` per job (`0007:570`, "TODO: use a pool").
  - The job is identified only by `fd` (`0007:577`), and the queue is LIFO, so completions are delivered in reverse order.
  - `handle_block` is invoked with the mutex held (`0007:545-553`), so workers stall behind user code.
  - `j->fd` is not bounds-checked against `fd_size` (`0007:549`).
- **Documentation drift.** The header names `selector_register_fd` and `selector_iteratate`, which do not exist (`0007:696-697`). `OP_WRITE` is `1 << 2`, skipping bit 1 (`0007:758`). `<sys/time.h>` is included for `struct timespec`, which lives in `<time.h>` (`0007:659`).

**Partial I/O and errno.** `EINTR`/`EAGAIN` from `pselect` are handled (`0007:607`). Every other error, including a single stale descriptor (`EBADF`), makes `selector_select` return `SELECTOR_IO`. `example/main.c:133` then shuts the whole server down.

**ADR conflicts.**
- **ADR-0003.** `fd_set`/`pselect` (`0007:287`, `0007:602`) with `ITEMS_MAX_SIZE = FD_SETSIZE` (`0007:220`). A correction to ADR-0002's table: because of `INVALID_FD` (`0007:389`), this code does not hit `FD_SET` undefined behaviour. `selector_register` instead refuses descriptors ≥ 1024 with `SELECTOR_IARGS`. The practical effect is the same cap of roughly 510 sessions, which is below FR-001's 1000 target and NFR-002. The signal wake-up (`0007:109-148`, `0007:586`) is what ADR-0003 replaces with a self-pipe.
- **ADR-0004.** `selector_notify_block` is the completion path for the thread-per-lookup resolver. The fd-keyed job, with no cancellation and no generation number, is the disconnect race. A `malloc` per notification breaks the bounded-memory rule. Our completion queue must carry a job handle (session pointer plus cancellation flag) rather than a bare fd, be drained without holding the lock while callbacks run, and wake the loop with one non-blocking byte on the self-pipe (`EAGAIN` on a full pipe is fine).
- **ADR-0010.** The in-loop `fprintf(stderr, …)` (`0007:616`) is a blocking write from the event loop; operational logging (NFR-021) needs the same care as the access log. The drain itself fits the existing API: register the log descriptor and set `OP_WRITE` interest only while the ring is non-empty.

**Verdict: replace the implementation, keep the API shape.** Keep `fd_handler`, `selector_key`, `register`/`unregister`/`set_interest`/`select`, and `handle_close` on unregister. Rewrite the backend:
- a `pollfd` array plus an fd-to-slot map, with bounds checks on every entry point;
- a self-pipe registered as an ordinary descriptor;
- a completion queue of job handles;
- dispatch that re-reads the item after every callback;
- `POLLERR`/`POLLHUP`/`POLLNVAL` mapped to the read and write callbacks, with `POLLNVAL` logged instead of being fatal;
- a timer facility (or a per-iteration hook) for NFR-008;
- `F_GETFL`;
- no globals.

## stm (patch 0008)

**Interface.** A non-opaque state machine whose events are the selector's events. The user fills `struct state_machine {initial, states[], max_state}`. Each `state_definition` has an `on_arrival`/`on_departure` pair and `on_read_ready`/`on_write_ready`/`on_block_ready` handlers that return the next state. `stm_handler_read/write/block/close` forward selector callbacks; `stm_state` returns the current id.

**Defects and edge cases.**
- **A global variable defined in the header (reproduced).** `struct selector_key *key;` (`0008:183`) is a tentative definition in every includer, and GCC 14 and Clang 21 fail to link two such files. Replace it with `struct selector_key;`, a declaration only.
- **`max_state` means two things.** The header calls it "number of states" (`0008:177`, `0008:164`), but the code uses it as the highest index (`0008:50`, `0008:76`; the test sets `max_state = C`). `stm_init` then requires `initial < max_state` (`0008:56`), so the last state can never be the initial one. If a user follows the documentation and passes a count, `states[max_state]` is read one past the end (`0008:50`).
- **Close is not idempotent.** `stm_handler_close` (`0008:127-131`) runs `on_departure` of the current state but leaves `current` set, so a second close runs it again. A session closed before its first event runs neither hook, which is correct. Since `example/socks5nio.c:320` never calls `stm_handler_close` at all, per-state cleanup is easy to miss on teardown (NFR-017).
- **`abort()` on bad input.** Every invalid transition or missing handler calls `abort()` (`0008:52`, `0008:59`, `0008:76`, `0008:94`, `0008:106`, `0008:118`). A bug in one session takes down every session. Keep the check, but make it a debug assertion plus a transition to the session's error state.
- The test case is named `test_buffer_misc` (`0008:311`), a copy-paste slip.

**Thread safety.** Main-thread only, as intended.

**ADR conflicts.** None. `on_block_ready` maps directly onto resolver completions (ADR-0004).

**Verdict: keep, fix.** Remove the global, give `max_state` one meaning (store a count and use `<`), make close idempotent, and replace `abort()` with an error-state transition in release builds.

## args (`args/args.c`, `args/args.h`)

**Interface.** `parse_args(argc, argv, struct socks5args*)` fills:
- the SOCKS address and port (defaults `0.0.0.0:1080`);
- the management address and port (defaults `127.0.0.1:8080`);
- `disectors_enabled` (default true; `-N` turns it off);
- up to `MAX_USERS = 10` `user:pass` pairs from `-u`.

It also handles `-h` and `-v`. The option string is `"hl:L:Np:P:u:v"` (`args.c:95`). BR-010 makes this option set the baseline until the course staff publishes the arguments document.

**Defects and edge cases.**
- **Port parsing** (`args.c:14-24`):
  - `errno` is not cleared before `strtol`, so a stale `ERANGE` can reject a valid port.
  - Port 0 is accepted, while the message says "1-65536" (`args.c:20`). The real upper bound is 65535.
  - `return 1` after `exit(1)` is dead code (`args.c:22`).
- **User parsing** (`args.c:28-43`). The first ':' splits the argument, so a password may contain ':' and a username may not. Empty names or passwords are accepted, as are names over 255 bytes (FR-010) and names with control characters or spaces (NFR-013). Duplicates are not detected. The parser writes into `argv` in place (`args.c:41`) and keeps pointers into it.
- **`getopt_long`** (`args.c:6`, `args.c:95`) is a GNU/BSD extension, not POSIX.1-2008 (C-001). The `long_options` table is empty anyway (`args.c:91`). POSIX `getopt` covers the full option set and matches NFR-019 (Utility Conventions).
- **Exit behaviour.** `-h` exits with status 1 and prints to stderr (`args.c:69`, `args.c:101`). By the usual convention, help goes to stdout with status 0. The default case prints the character as an integer (`args.c:135`), and `getopt` has already printed its own message.
- `exit()` inside the parser (`args.c:21`, `:34`, `:123`, `:136`, `:147`) makes it untestable with `check`.
- `char *socks_addr` points at string literals (`args.c:77`, `args.c:80`, `args.h:16`); it should be `const char *`.
- Placeholder text "2025/1 -- Grupo X" and "AQUI VA LA LICENCIA" (`args.c:49-50`), and the misspelling `disectors`.
- Passwords on the command line are visible in `ps`. This is inherent to `-u`; the report should state it, and the value must never be logged (NFR-011).

**Thread safety.** Not relevant (called once at startup). `getopt` itself is not reentrant.

**ADR conflicts.** None.

**Verdict: replace, keep the option set.** Write a POSIX `getopt` parser that returns an error value instead of exiting, validates with the NFR-013 rules, prints help to stdout with status 0, and is shared with the management client so the options stay uniform (NFR-020).

## example/main.c

**Interface.** The server entry point. It parses an optional port, opens an IPv4 passive socket, initialises the selector with `SIGALRM` and a 10 s timeout, registers the passive socket with `socksv5_passive_accept`, and loops `selector_select` until `SIGINT`/`SIGTERM`.

**Defects and edge cases.**
- **Signal handling** (`main.c:30-36`, `main.c:96-97`):
  - The flag is `static bool done`, not `volatile sig_atomic_t`, so the compiler may keep it in a register and the loop may never see the change.
  - `printf` in the handler is not async-signal-safe.
  - `signal()` has implementation-defined semantics; `sigaction` should be used.
  - `SIGTERM` is not in the selector's blocked set, so a signal that lands just before `pselect` waits out the 10 s timeout (`main.c:106`).
  - With ADR-0003, `SIGINT`/`SIGTERM` should write to the self-pipe.
- **Exit status.** A clean shutdown sets `err_msg = "closing"` (`main.c:140`), then calls `perror("closing")` and returns 1 (`main.c:152`). FR-012 requires status 0. The `goto finally` jumps skip the initialiser of `int ret = 0;` (`main.c:143`); this is legal C, but fragile.
- **Arguments.** The port check accepts 0 (`main.c:50`), and `errno` is not cleared before `strtol` (`main.c:49`). `args.c` is not used.
- **Socket setup.**
  - IPv4 only on `INADDR_ANY` (`main.c:69-70`), with no listen-address option (BR-010 `-l`) and no IPv6 listener.
  - `listen` backlog of 20 (`main.c:89`), far below a 500-session burst (FR-001); use `SOMAXCONN`.
  - The return value of `setsockopt` is ignored.
- **Other.**
  - `close(0)` (`main.c:61`) makes the next descriptor, the server socket, fd 0. That works, but it surprises tools.
  - `SIGPIPE` is not ignored; the code relies on every `send` passing `MSG_NOSIGNAL`.
  - Any `SELECTOR_IO` from one iteration ends the server (`main.c:133`).
  - `"socks5.h"` (`main.c:26`) is not provided.
- `socksv5_pool_destroy()` runs after `selector_destroy` (`main.c:160`). The order is right, but see the pool leak in socks5nio.

**ADR conflicts.** ADR-0003 (`SIGALRM` wake-up, `main.c:104`). ADR-0010: startup messages go to stdout (`main.c:79`), which is the default access-log sink, so operational output must move to stderr (NFR-021).

**Verdict: replace, keep the flow.** Keep the outline (parse, listen non-blocking, register the passive socket, loop, orderly teardown), and fix the signals, exit codes, dual-stack listeners, backlog, `SIGPIPE`, and `RLIMIT_NOFILE` (NFR-009).

## example/socks5nio.c

**Interface.** A partial SOCKSv5 session. The file is elided with `…` at lines 54, 73, 84, 99 and 281, and it depends on `hello.h`, `request.h` and `socks5nio.h`, which were not provided (`socks5nio.c:15-20`). The visible parts are:
- the state enum (`HELLO_READ`, `HELLO_WRITE`, …, `DONE`, `ERROR`);
- one `struct socks5` per session, holding a `state_machine` and unions of per-state structs for the client and origin sides (`socks5nio.c:83-99`);
- reference counting plus an object pool (`socks5nio.c:105-143`);
- `socksv5_passive_accept`;
- the HELLO read and process steps;
- top-level handlers that forward to `stm` and call `socksv5_done` on `DONE`/`ERROR`, which unregisters and closes both descriptors.

**Defects and edge cases.**
- **`EAGAIN` and `EINTR` kill the session.** `hello_read` treats every `n <= 0` from `recv` as `ERROR` (`socks5nio.c:239`, `socks5nio.c:251`), including `EAGAIN`/`EINTR` after a spurious or stale wake-up (see the selector's fd-reuse case). If the read buffer is full, `count == 0` gives `recv(…, 0, …) == 0`, which is also treated as EOF. This violates NFR-007's "resume where it stopped".
- **No `0xFF` reply (FR-009).** When no method is acceptable, `hello_process` writes the reply into the buffer (`socks5nio.c:263`) but returns `ERROR` immediately (`socks5nio.c:267`). The session closes before the reply is sent; RFC 1928 requires sending `0xFF` and then closing. The reply hard-codes method `0x00` instead of the selected method (`socks5nio.c:263`). `hello_read_init` never initialises `d->method` (`socks5nio.c:215-222`), so a pooled session can start with a stale value. The comma operator at `socks5nio.c:221` works, but it hides a call.
- **`EMFILE` busy loop.** Any `accept` failure (`socks5nio.c:169-172`), including `EMFILE`/`ENFILE`, just returns. The passive socket stays readable and the loop spins (NFR-010). `selector_fd_set_nio` has the `F_GETFD` bug described under selector. The comment at `socks5nio.c:179-181` acknowledges the missing backpressure.
- **`abort()` on cleanup.** `socksv5_done` calls `abort()` if `selector_unregister_fd` fails (`socks5nio.c:333`). If `origin_fd` is set but was never registered (for example, a connect that failed before registration), the server crashes during cleanup.
- **Teardown skips per-state cleanup.** `socksv5_close` destroys the session without calling `stm_handler_close` (`socks5nio.c:320-322`), so the current state's `on_departure` (for example `hello_read_close`, `socks5nio.c:278`) never runs.
- **Pool and reference-count leaks.**
  - A pooled session (`socks5nio.c:121-126`) keeps its `references` value and its `origin_resolution`.
  - `socksv5_pool_destroy` calls `free(s)` instead of `socks5_destroy_` (`socks5nio.c:141`), which leaks any `addrinfo` still attached.
  - `pool`, `pool_size`, `max_pool` and `socks5_new` are in the elided parts.
  - With a correct rewrite, a fixed pool is optional: the session struct is one allocation of about 2×4 KiB (NFR-024).
- **Resolver race.** `freeaddrinfo(s->origin_resolution)` on the main thread (`socks5nio.c:107`) while a detached resolver thread may still own the session is the race ADR-0004 removes. The visible code shows no reference held by the resolver.

**Thread safety.** The pool globals are main-thread only. The resolver interaction is elided and is unsafe per ADR-0004.

**ADR conflicts.**
- ADR-0003: it relies on the selector's signal wake-up.
- ADR-0004: thread-per-lookup with `addrinfo` ownership on the session.
- ADR-0010: no access record at session end. FR-040 needs a hook in `socksv5_done`/close.

**Verdict: replace, keep the patterns.** Keep:
- one allocation per session;
- unions of per-state structs;
- `stm` driving `fd_handler` callbacks via `ATTACHMENT(key)`;
- a single "done" path that unregisters both sides.

Rewrite the handlers so that `EAGAIN`/`EINTR` mean "try later", every reply is flushed before closing, cleanup never aborts, and `stm_handler_close` runs exactly once (NFR-017).

## What the missing patch 0002 most likely contained

**Evidence.**
- The series is numbered `[PATCH 1/8]` to `[PATCH 8/8]` (`0001:4` … `0008:4`), so 0002 is patch 2 of the same `git format-patch` run, removed afterwards.
- Patches 0003 to 0008 apply cleanly to a tree containing only 0001. Every file in the series is created as new (`new file mode`), and no patch modifies another's file. So 0002 created files that no later patch touches.
- **No patch adds a build file**, yet the series ships six `check` test programs, each with its own `main` (for example `0003:396`, `0007:1024`). Two of them `#include` the module's `.c` file to reach static functions (`0003:293`, `0007:861`). They need a build description with per-test targets that do *not* also link the module object, plus `-lcheck`. The statement requires `make` (C-002), and none of the material shows how the tests were ever built.
- **The series is ordered by dependency, not by date.** Author dates jump around: 0001 is 2018-03-15 12:59, 0003 is 2017-09-17, 0004 is 2018-03-15 13:02, and 0007/0008 are 2017-09-23 (`000N:3`). Yet each patch comes after the patches it includes: 0004 after `buffer.h` (0003), 0006 after `parser.h` (0005), 0008 after `selector.h` (0007, `0008:242`). Position 2 therefore holds something that depends on nothing else in the series.
- `example/socks5nio.c` depends on `hello.h` and `request.h` (`socks5nio.c:15-16`), the SOCKS5 method-negotiation and request parsers, and `example/main.c` on `socks5.h` (`main.c:26`). `netutils_test.c` names its suite function `hello_suite` inside a suite called "socks" (`0004:243`, `0004:247`). That looks like boilerplate copied from a SOCKS `hello` parser test.

**Hypotheses, ranked.**
1. **Build scaffolding (most likely).** A `Makefile` or `CMakeLists.txt` (perhaps with `.gitignore`) defining the library objects, the per-test targets and `-lcheck`. It has no source dependency, which fits position 2 right after `tests.h` ("project scaffolding first"). It would have been withheld if it listed solution sources (`hello.c`, `request.c`, `socks5nio.c`, `main.c`), or because it used CMake while the assignment requires `make` (C-002).
2. **The SOCKS `hello` parser** (`hello.c`, `hello.h`, `hello_test.c`, using `parser`/`buffer`). This fits the `hello_suite` boilerplate and would explain why the staff removed it: it solves part of the assignment (§2.8a forbids third-party code that solves the core, and the staff would not hand out the answer). It fits the dependency order poorly, because `hello_consume(buffer*, …)` (`socks5nio.c:242`) needs `buffer.h`, which only arrives in 0003.
3. Something trivial (README, licence, `.gitignore`). This is possible but would have had no reason to be withheld.

**Consequence.** Nothing we need is missing. We write our own `Makefile` (C-002, NFR-022) and our own `hello` parser in any case. Staff question 5 (`docs/staff-questions.md`) can be narrowed to "was 0002 a build file or the hello parser, and was it withheld on purpose?"

## Cross-cutting recommendations for the rewrite

- **Error and EINTR policy in one place.** Every I/O callback treats `EINTR` and `EAGAIN`/`EWOULDBLOCK` as "wait for the next readiness", and `EINPROGRESS` on connect as "subscribe `OP_WRITE`, then check `SO_ERROR`". None of the course code does this consistently.
- **No `abort()` reachable from network input.** Keep invariants as debug assertions, and in release builds move the session to its error state.
- **No globals except a single, documented self-pipe** (`conf`, `key`, the `stm.h` global, the pool globals all go).
- **Tests to port and extend:** the buffer boundary tests, parser byte-by-byte tests over all 256 byte values, selector register/unregister at every capacity edge, and stm close idempotence. Run them under ASan/UBSan (NFR-016), with the probes above as the first red tests.
