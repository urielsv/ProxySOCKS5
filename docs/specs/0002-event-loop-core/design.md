# Event-loop core: design

For a narrative explanation of these modules, with diagrams and the reasoning behind each choice, see the [event-loop core guide](../../guide/README.md).

## Modules touched

All modules are new under `src/` (ADR-0017). `common/` and `core/` compile into one static archive, `build/<profile>/libcore.a`, linked into `bin/socks5d`, `bin/socks5ctl` and every test binary (ADR-0020, ADR-0023). Includes are written from `src/` (`#include "common/buffer.h"`, `-Isrc`). Each module's `.c` includes its own header first, which keeps every header self-contained (criterion 2). Public symbols carry the module prefix; everything else is `static`.

```text
src/common/  util.h  buffer.{c,h}  parser.{c,h}  netutil.{c,h}  cli.{c,h}  log.{c,h}
src/core/    selector.{c,h}  stm.{c,h}  resolver.{c,h}  logsink.{c,h}
tests/common/  buffer_test.c  parser_test.c  netutil_test.c  cli_test.c  log_test.c
tests/core/    selector_test.c  selector_wake_test.c  selector_timeout_test.c  stm_test.c  resolver_test.c  logsink_test.c
               link_a.c  link_b.c   (one binary: both include every header, criterion 3)
```

Dependencies point down only: `core → common`; nothing in `common/` includes `core/`. The only upward calls are function pointers the caller registers (`fd_handler`, `state_definition`, the selector wake handler, the log notify callback).

### Attribution (C-004, ADR-0002)

Every derived file starts with:

```c
/*
 * Derived from reference/course-material/parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch
 * (src/selector.c, src/selector.h) by Juan F. Codagnone.
 * Rewritten and extended by the ProxySOCKS5 team.
 */
```

| Our file | Derived from | Author |
|---|---|---|
| `common/buffer.{c,h}`, `tests/common/buffer_test.c` | `parches/0003-buffer.c-buffer-con-acceso-directo.patch` | Juan F. Codagnone |
| `common/netutil.{c,h}`, `tests/common/netutil_test.c` | `parches/0004-netutils.c-peque-as-utilidades.patch` | Juan F. Codagnone |
| `common/parser.{c,h}`, `tests/common/parser_test.c` | `parches/0005-parser.c-peque-o-motor-para-parsers-lexers.patch` | Juan F. Codagnone |
| `common/util.h` | `parches/0001-test.h-helpers-para-testing.patch` | Juan F. Codagnone |
| `common/cli.{c,h}` | `args/args.c`, `args/args.h` | Course staff |
| `core/selector.{c,h}`, `tests/core/selector_test.c` | `parches/0007-selector.c-un-muliplexor-de-entrada-salida.patch` | Juan F. Codagnone |
| `core/stm.{c,h}`, `tests/core/stm_test.c` | `parches/0008-stm.c-peque-o-motor-de-maquina-de-estados.patch` | Juan F. Codagnone |
| `core/resolver.{c,h}` | `parches/0007-…` (`selector_notify_block` completion path it replaces) | Juan F. Codagnone |

`log`, `logsink` and the remaining tests are original and carry no header. The Makefile lists the derived files in `DERIVED_SRCS`; `make lint` runs `tools/lint/check-attribution.sh $(DERIVED_SRCS)`, which fails when a file lacks the `Derived from reference/course-material/` line (criterion 1).

### `common/util.h`

```c
#define ARRAY_LEN(x) (sizeof(x) / sizeof((x)[0]))
```

The one array-length macro, parenthesised (the course `N(x)` was not). It replaces `tests.h`.

### `common/buffer`

Kept from patch 0003: a caller-owned linear buffer with read and write pointers for zero-copy I/O. The changes are the contracts.

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct buffer {
    uint8_t *data, *limit, *read, *write;   /* data <= read <= write <= limit */
} buffer;

bool     buffer_init(buffer *b, size_t n, uint8_t *data);    /* false on NULL or n == 0 */
uint8_t *buffer_write_ptr(buffer *b, size_t *nbyte);         /* contiguous free bytes up to limit */
bool     buffer_write_adv(buffer *b, size_t n);              /* false, unchanged, if n > free */
uint8_t *buffer_read_ptr(buffer *b, size_t *nbyte);          /* contiguous unread bytes */
bool     buffer_read_adv(buffer *b, size_t n);               /* false, unchanged, if n > unread; resets when empty */
bool     buffer_read(buffer *b, uint8_t *out);               /* false on empty */
bool     buffer_write(buffer *b, uint8_t c);                 /* false on full */
void     buffer_compact(buffer *b);                          /* memmove unread bytes to data */
void     buffer_reset(buffer *b);
bool     buffer_can_read(const buffer *b);
bool     buffer_can_write(const buffer *b);
```

The header documents that free space before `read` is reachable only after `buffer_compact` or after the buffer empties. Callers pass `(size_t)n` only after checking `n > 0` from `recv`/`send`, so a `-1` can no longer slip in as an advance (`size_t` parameters, criterion 6). Plain external functions; no `inline` split between header and source.

### `common/parser`

Kept from patch 0005: a table-driven, byte-at-a-time engine. Changed: embeddable, validated once, a 256-entry class table, an explicit no-match event, constant-expression `PARSER_ANY`.

```c
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PARSER_ANY = 1 << 8 };                    /* class bits must be > PARSER_ANY */
#define PARSER_EVENT_NO_MATCH UINT_MAX

struct parser_event {
    unsigned type;
    uint8_t  data[3];
    uint8_t  n;
    struct parser_event *next;
};

struct parser_state_transition {
    int      when;                               /* 0x00..0xFF literal, PARSER_ANY, or class mask */
    unsigned dest;
    void   (*act1)(struct parser_event *ret, uint8_t c);   /* required */
    void   (*act2)(struct parser_event *ret, uint8_t c);   /* optional */
};

struct parser_definition {
    unsigned states_count;
    const struct parser_state_transition **states;
    const size_t *states_n;
    unsigned start_state;
};

struct parser {                                   /* embedded in the owner, no heap */
    const unsigned *classes;                      /* 256 entries */
    const struct parser_definition *def;
    unsigned state;
    struct parser_event e1, e2;
};

bool  parser_definition_valid(const struct parser_definition *def);
void  parser_init(struct parser *p, const unsigned *classes, const struct parser_definition *def);
void  parser_reset(struct parser *p);
const struct parser_event *parser_feed(struct parser *p, uint8_t c);
const unsigned *parser_no_classes(void);          /* static const unsigned[256] of zeros */
```

`parser_feed` clears `e1` and `e2` completely on entry. When nothing matches it returns `e1` with `type = PARSER_EVENT_NO_MATCH`, `n = 0`, `next = NULL` and keeps the state. Literal matching compares `when == c`; `PARSER_ANY` matches everything; a class mask matches when `classes[c] & when`. Definitions are static tables, so `parser_definition_valid` runs once in each protocol module's unit test and in a debug-only assertion in `parser_init`; the engine itself does no per-byte bounds checks beyond the 256-entry table.

### `common/netutil`

Kept from patch 0004: the address formatter, rewritten. Dropped: `sock_blocking_write` and `sock_blocking_copy` (C-005). Added: IP-literal parsing and the SIGPIPE platform switch (ADR-0011). This is the one file that defines `_DARWIN_C_SOURCE` (under `#ifdef __APPLE__`, before any include) so `SO_NOSIGPIPE` is visible with `_POSIX_C_SOURCE`.

```c
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#define NETUTIL_ADDRSTRLEN (INET6_ADDRSTRLEN + 8)   /* "[" addr "]" ":" 5 digits NUL */

#ifdef MSG_NOSIGNAL
#define NETUTIL_SEND_FLAGS MSG_NOSIGNAL
#else
#define NETUTIL_SEND_FLAGS 0
#endif

int  netutil_sockaddr_format(char *buf, size_t size, const struct sockaddr *sa);
bool netutil_parse_ip(const char *text, uint16_t port, struct sockaddr_storage *out, socklen_t *len);
int  netutil_set_nosigpipe(int fd);                 /* 0 or -1 with errno; no-op where SO_NOSIGPIPE is absent */
```

`netutil_sockaddr_format` renders the full text into a local `char[NETUTIL_ADDRSTRLEN]` with `inet_ntop` and one `snprintf`, then copies it with one `snprintf(buf, size, "%s", text)`. It returns the full length, like `snprintf`, so `ret >= size` means truncated. NULL or an unknown family gives `-` (the **access record** placeholder, ADR-0010).

### `common/cli`

Validators for values that arrive through POSIX `getopt` (NFR-019). Each program owns its option string and loop; these functions keep validation identical in both (NFR-020) and testable without `exit`.

```c
enum cli_status { CLI_OK, CLI_EEMPTY, CLI_EFORMAT, CLI_ERANGE, CLI_ETOOLONG, CLI_ECHARSET };

#define CLI_CRED_MAX 255

struct cli_credentials {
    char   user[CLI_CRED_MAX + 1];
    char   pass[CLI_CRED_MAX + 1];
    size_t user_len, pass_len;
};

enum cli_status cli_parse_port(const char *s, uint16_t *out);
enum cli_status cli_parse_uint(const char *s, unsigned long min, unsigned long max, unsigned long *out);
enum cli_status cli_parse_credentials(const char *arg, struct cli_credentials *out);
bool            cli_username_valid(const char *s, size_t len);   /* 1..255 bytes of 0x21..0x7E except ':' */
const char     *cli_strerror(enum cli_status st);
```

`cli_parse_uint` checks every byte is a digit before calling `strtoul`, sets `errno = 0` first, and checks `ERANGE` and the range after. `cli_username_valid` is the NFR-013 rule; the **user store** (0004) reuses it rather than defining its own. The password may contain `:` and any byte except NUL. Tests run each case in check's default fork mode, so `getopt`'s global `optind` never needs a non-POSIX reset.

### `common/log`

Leveled operational log on stderr (NFR-021), with two modes. **Direct mode** (before the loop and after it) writes each line with one `write`. **Ring mode** (while the loop runs) appends lines to a fixed ring that `core/logsink` drains when stderr is writable, so the loop never waits on a full pipe (C-005, the audit's in-loop `fprintf` finding). This is the ADR-0010 pattern applied to stderr; the same limit applies when stderr is a regular file.

```c
#include <stdbool.h>

enum log_level { LOG_LEVEL_ERROR, LOG_LEVEL_WARN, LOG_LEVEL_INFO, LOG_LEVEL_DEBUG };
enum log_drain_status { LOG_DRAIN_EMPTY, LOG_DRAIN_MORE, LOG_DRAIN_ERROR };
enum log_detach_mode { LOG_DETACH_FLUSH, LOG_DETACH_DISCARD };

#define LOG_LINE_MAX 512
#define LOG_RING_SIZE 16384

#if defined(__GNUC__)
#define LOG_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define LOG_PRINTF(f, a)
#endif

void        log_init(const char *program, int fd);         /* program truncated to 32 bytes; fd normally STDERR_FILENO */
void        log_set_level(enum log_level level);           /* default LOG_LEVEL_INFO */
enum log_level log_get_level(void);
bool        log_enabled(enum log_level level);
bool        log_level_parse(const char *s, enum log_level *out);
const char *log_level_name(enum log_level level);
void        log_emit(enum log_level level, const char *fmt, ...) LOG_PRINTF(2, 3);

void        log_attach(void (*notify)(void *ctx), void *ctx);   /* enter ring mode */
void        log_detach(enum log_detach_mode mode);              /* leave ring mode; see below */
bool        log_pending(void);
enum log_drain_status log_drain(void);                           /* one write of <= PIPE_BUF bytes to fd */
int         log_descriptor(void);                                /* the fd given to log_init */
void       *log_attachment(void (*notify)(void *ctx));           /* ctx if attached with this notify, else NULL */
```

`log_detach(LOG_DETACH_FLUSH)` writes the whole ring with direct writes, continuing after partial writes and `EINTR`, then writes `warn: <n> log lines dropped` if any line was dropped since the last report. It stops at the first other error (including `EAGAIN`, so the caller makes the descriptor blocking first) and discards the rest. `log_detach(LOG_DETACH_DISCARD)` drops the ring and the count without writing. Both leave ring mode. `log_descriptor` and `log_attachment` let `logsink` check that it attaches to the log's own descriptor and find its sink without a second global.

Line format: `2026-12-04T15:02:11.042Z socks5d warn: <message>`. The message is formatted with `vsnprintf` into a `LOG_LINE_MAX` stack buffer, sanitised (bytes `< 0x20` and `0x7F` become `?`), and truncated with `...`. The log never receives passwords: callers log usernames and addresses only, and no log call takes a password argument (NFR-011, checked in review).

`log_emit` is loop-thread only. Resolver workers never log; they report through job results.

### `core/selector`

The course API shape (patch 0007) on a new backend (ADR-0003). Removed: `selector_init`/`selector_close`, the `conf` global, signal wake-up, `pselect`, `fd_set`. Added: generation ids, deadlines, `handle_timeout`, the self-pipe and its wake handler, and `SELECTOR_NOTREG`/`SELECTOR_STALE`.

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct fdselector *fd_selector;

typedef enum {
    SELECTOR_SUCCESS, SELECTOR_ENOMEM, SELECTOR_MAXFD, SELECTOR_IARGS,
    SELECTOR_FDINUSE, SELECTOR_IO, SELECTOR_NOTREG, SELECTOR_STALE,
} selector_status;

typedef enum { OP_NOOP = 0, OP_READ = 1 << 0, OP_WRITE = 1 << 1 } fd_interest;

typedef struct { int fd; uint32_t gen; } selector_id;

struct selector_key {
    fd_selector s;
    int         fd;
    void       *data;
    selector_id id;
};

typedef struct fd_handler {
    void (*handle_read)(struct selector_key *key);
    void (*handle_write)(struct selector_key *key);
    void (*handle_block)(struct selector_key *key);
    void (*handle_close)(struct selector_key *key);
    void (*handle_timeout)(struct selector_key *key);
} fd_handler;

const char     *selector_error(selector_status st);
fd_selector     selector_new(size_t initial_capacity);       /* NULL on failure, nothing leaked */
void            selector_destroy(fd_selector s);              /* NULL-safe; deferred inside a callback */
selector_status selector_register(fd_selector s, int fd, const fd_handler *h,
                                  fd_interest interest, void *data, selector_id *id_out);
selector_status selector_unregister_fd(fd_selector s, int fd);
selector_status selector_set_interest(fd_selector s, int fd, fd_interest interest);
selector_status selector_set_interest_key(struct selector_key *key, fd_interest interest);
selector_status selector_set_timeout(fd_selector s, int fd, uint32_t ms);   /* 0 clears */
selector_status selector_select(fd_selector s);                              /* one iteration */
selector_status selector_notify_block(fd_selector s, selector_id id);        /* loop thread only */
void            selector_wake(fd_selector s);                                /* any thread, signal-safe */
selector_status selector_set_wake_handler(fd_selector s, void (*fn)(void *ctx), void *ctx);
size_t          selector_count(const fd_selector s);                         /* registrations, for fds_in_use */
int             selector_fd_set_nio(int fd);                                 /* F_GETFL | O_NONBLOCK */
```

Only `selector_wake` is thread-safe. It is a single `write` of one byte to the non-blocking write end of the self-pipe, which makes it async-signal-safe; `EAGAIN` is ignored because a byte is already pending. `socks5d`'s `SIGINT`/`SIGTERM` handler sets a `volatile sig_atomic_t` flag and calls `selector_wake` through a pointer stored before the handler is installed (0003). The self-pipe's read end is an internal registration, so it counts in `selector_count`. Every producer, thread or signal handler, must stop before `selector_destroy` closes the pipe.

### `core/stm`

Patch 0008's engine, fixed, plus timeouts.

```c
#include <stdbool.h>

struct selector_key;                       /* declaration only: no object in the header */

struct state_definition {
    unsigned state;
    void     (*on_arrival)(unsigned state, struct selector_key *key);
    void     (*on_departure)(unsigned state, struct selector_key *key);
    unsigned (*on_read_ready)(struct selector_key *key);
    unsigned (*on_write_ready)(struct selector_key *key);
    unsigned (*on_block_ready)(struct selector_key *key);
    unsigned (*on_timeout)(struct selector_key *key);
};

struct state_machine {
    unsigned initial;
    unsigned error_state;
    unsigned states_count;                 /* a count: valid states are 0 .. states_count - 1 */
    const struct state_definition *states;
    const struct state_definition *current; /* NULL until the first event */
    bool closed;                           /* set by close before it runs on_departure */
    bool departing;                        /* true while on_departure runs */
};

bool     stm_init(struct state_machine *stm);
unsigned stm_state(const struct state_machine *stm);
unsigned stm_handler_read(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_write(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_block(struct state_machine *stm, struct selector_key *key);
unsigned stm_handler_timeout(struct state_machine *stm, struct selector_key *key);
void     stm_handler_close(struct state_machine *stm, struct selector_key *key);
```

Each per-session `fd_handler` forwards its five callbacks to these (0003). The state machine does not set deadlines; the session's `on_arrival` calls `selector_set_timeout` with the phase deadline (ADR-0021). A self-transition runs no hooks, so it does not reset that deadline.

`closed` and `departing` are public because the session embeds the struct by value; only the state machine writes them. Rules for state authors, also written in `stm.h`:

- **Owner release.** Only `on_arrival` of a transition target (the terminal arrival, e.g. DONE) may free the session that owns the state machine (after `stm_handler_close`). Event handlers, the initial `on_arrival` and `on_departure` may close the machine but must not free it, because dispatch reads the machine after they return.
- **Error state.** `on_arrival` of `error_state` must clear the session's interest or end the session; otherwise level-triggered `poll` keeps reporting the event and the loop spins.

### `core/resolver`

New, replacing the course's thread-per-lookup completion path (ADR-0004).

```c
#include <netdb.h>
#include <stdint.h>
#include "core/selector.h"

struct resolver;

typedef int (*resolver_lookup_fn)(const char *host, const char *port,
                                  const struct addrinfo *hints, struct addrinfo **res);

struct resolver_config {
    unsigned           workers;          /* default 16 */
    unsigned           queue_capacity;   /* default 1024, the max-clients default */
    resolver_lookup_fn lookup;           /* NULL = getaddrinfo; tests pass a controllable stub */
};

typedef struct { uint32_t slot; uint32_t gen; } resolver_job_id;

enum resolver_status { RESOLVER_OK, RESOLVER_FULL, RESOLVER_IARGS, RESOLVER_STALE, RESOLVER_ENOMEM, RESOLVER_ETHREAD };

struct resolver_result {
    int              gai_error;     /* 0 or an EAI_* code */
    int              sys_errno;     /* errno when gai_error == EAI_SYSTEM */
    struct addrinfo *addrs;         /* caller owns it after resolver_take; free with freeaddrinfo */
    uint32_t         latency_ms;    /* submit to completion, queue wait included */
};

struct resolver     *resolver_new(fd_selector s, const struct resolver_config *cfg);
void                 resolver_destroy(struct resolver *r);
enum resolver_status resolver_submit(struct resolver *r, const char *host, uint16_t port,
                                     selector_id owner, resolver_job_id *out);
enum resolver_status resolver_take(struct resolver *r, resolver_job_id id, struct resolver_result *out);
enum resolver_status resolver_cancel(struct resolver *r, resolver_job_id id);
```

`resolver_new` installs its drain function with `selector_set_wake_handler`, so a selector has at most one resolver. Every `resolver_*` function is loop-thread only. `resolver_destroy` called from `handle_block` is deferred until the drain unwinds, so that callback must not destroy the selector. `socks5ctl` never creates one (ADR-0020). The defaults are starting points; 0006's stress runs set the final values (ADR-0004). Workers and the main program link with `-pthread` (0001 Makefile).

### `core/logsink`

The selector side of the log's ring mode, shared by both programs.

```c
#include "core/selector.h"

selector_status logsink_attach(fd_selector s, int fd);   /* registers fd with OP_NOOP, then log_attach */
void            logsink_detach(fd_selector s);           /* restore flags, flush, then unregister */
```

`logsink_attach` saves `fcntl(fd, F_GETFL)` and sets `O_NONBLOCK`. The flag lives on the open file description, which stderr shares with the parent shell or terminal, so the normal detach puts it back.

The log's notify callback sets `OP_WRITE` on the sink registration; `handle_write` calls `log_drain` and drops back to `OP_NOOP` on `LOG_DRAIN_EMPTY`. The sink records why its registration ends, and `handle_close` acts on it:

| Path | Ring | Descriptor flags |
|---|---|---|
| `logsink_detach`, called after the loop stops | `log_detach(LOG_DETACH_FLUSH)` once the flags are restored, then unregister | Restored first, so the flush blocks |
| Server shutdown | Drain through the selector within the shutdown budget, then use `logsink_detach_nowait` | Discard anything left at the deadline and restore the original flags |
| `log_drain` → `LOG_DRAIN_ERROR` (`EPIPE`, `EBADF`) | `log_detach(LOG_DETACH_DISCARD)` | Untouched |
| `selector_set_interest_key` fails, `POLLNVAL`, or `selector_destroy` with the sink registered | `log_detach(LOG_DETACH_DISCARD)` | Untouched: the number may already name another file, and keeping `O_NONBLOCK` stops later direct writes from blocking the loop |

After any path, later lines go out in direct mode, where a failing `write` is ignored.

## Data and state

### Selector

```c
struct slot {                         /* indexed by fd */
    const fd_handler *handler;        /* NULL = free */
    void             *data;
    uint32_t          gen;            /* bumped on every unregister */
    fd_interest       interest;
    size_t            index;          /* position in pfds and ids */
    int64_t           deadline_ns;    /* CLOCK_MONOTONIC; 0 = none */
};

struct fdselector {
    struct slot   *slots;   size_t slots_cap;            /* doubles until it holds fd + 1 */
    struct pollfd *pfds;    selector_id *ids;            /* parallel arrays, one entry per registration */
    size_t         length, capacity, count;              /* used entries, allocated entries, live registrations */
    unsigned       depth;                                /* dispatch passes and handle_close calls in progress */
    bool           dispatching, destroying, destroy_requested, dirty;   /* dirty: dead entries to compact */
    int            wake_r, wake_w;                       /* self-pipe, O_NONBLOCK | FD_CLOEXEC */
    void         (*wake_handler)(void *); void *wake_context;
};
```

- **Register.** Grow `slots` if `fd >= slots_cap` (checked against the soft `RLIMIT_NOFILE` first; the capacity doubles from its current value, and the new tail is zeroed), grow `pfds` and `ids` together if they are full, then append an entry with `revents = 0`, store `{fd, slot.gen}` in `ids[length]` and record the position in `slot.index`. An `OP_NOOP` registration stores `pollfd.fd = -1`, which `poll` ignores, so a hung-up peer cannot spin the loop.
- **Unregister.** Capture the handler, `data` and id, mark the dense entry dead (`pfds[index].fd = -1`, `ids[index].fd = -1`), reset the slot to free with `gen + 1`, decrement `count` and set `dirty`; only then call `handle_close`, so a nested unregister of the same fd gets `SELECTOR_NOTREG`. During dispatch nothing is moved. Compaction is a stable, in-order filter: it walks the dense arrays, copies each entry whose `ids[i].fd >= 0` down to the next free index and updates that slot's `index`, so live entries keep their order. It runs at the end of `selector_select`, or right after an unregister made outside dispatch and destroy.
- **One iteration.**
  1. Read `CLOCK_MONOTONIC`. Timeout = time to the nearest live deadline, rounded up to whole milliseconds and capped at `INT_MAX`, 0 when it is already due, or `-1` when no deadline is set. The scan is O(n), the same order as `poll` itself.
  2. `poll(pfds, length, timeout)`. On `EINTR`, poll once more with timeout 0 so a wake byte written by the interrupting signal handler is dispatched in this call; a second `EINTR` returns `SELECTOR_SUCCESS`; other errors return `SELECTOR_IO`.
  3. Read the clock again into a local `now`. Increment `depth` and set `dispatching`. Dispatch over `i < length` as it was at `poll` time, looking the slot up again from `ids[i]` before and after every callback and skipping the entry when the slot is free or its `gen` differs. Order per entry: `POLLNVAL` → log and unregister; `OP_NOOP` → nothing; read (`POLLIN` with `OP_READ`); then write (`POLLOUT` with `OP_WRITE`, generation and interest re-checked, skipped when a destroy was requested). `POLLERR|POLLHUP` runs one handler only: `handle_read` when the interest includes `OP_READ`, else `handle_write` when it includes `OP_WRITE` (criterion 35).
  4. Fire deadlines: for each live entry with `0 < deadline_ns <= now`, clear the deadline, then call `handle_timeout`. `selector_set_timeout` reads `CLOCK_MONOTONIC` itself instead of using `now`, so a deadline that an I/O or wake handler re-arms in step 3 lands in the future and does not fire in step 4 (a resolver result that arrives as the RESOLVING deadline expires wins, ADR-0021). The `poll` timeout rounds up, so a deadline never fires early. Steps 3 and 4 both stop as soon as `destroy_requested` is set.
  5. Clear `dispatching` and leave the scope: if `depth` drops to 0 with a destroy requested, destroy the selector and return `SELECTOR_SUCCESS`; otherwise compact if dirty.
- **Wake.** The internal read handler reads the pipe until `EAGAIN`, end of file or 64 KiB, whichever comes first, retrying `EINTR`, so producers that keep writing cannot hold the loop; then it calls `wake_handler(wake_context)` once. Bytes left over make the pipe readable again on the next iteration.
- **Destroy.** Set `destroying`. For each fd in ascending order whose slot is live, unregister. Handlers that unregister other descriptors from `handle_close` find them already free or free them themselves; each `handle_close` runs once. Then close the pipe and free the arrays.
- **Destroy from a callback.** `depth` covers each dispatch pass and each `handle_close` call. `selector_destroy` called while it is non-zero only sets `destroy_requested`: the current handler returns, no further handler of that iteration runs, `selector_register` and `selector_select` return `SELECTOR_IARGS`, and the outermost `selector_select` or `selector_unregister_fd` destroys the selector before returning `SELECTOR_SUCCESS`, so the caller must not use it afterwards and loops stop on a flag of their own. A `selector_destroy` from a `handle_close` that destroy itself runs is a no-op.

### State machine

`current == NULL` before the first event. `stm_handler_*` first runs `on_arrival(initial)` when `current` is NULL, then calls the current state's handler. If the handler is NULL or returns `>= states_count`, the next state is `error_state` and an error is logged. The error names the state and the event (`read`, `write`, `block`, `timeout`). A different next state sets `departing`, runs `on_departure(old)`, clears `departing`, then, unless the departure closed the machine, runs `on_arrival(new)` and returns without touching the machine again, so that arrival may release the owner. The same next state runs no hook. `stm_handler_close` sets `closed`, then runs `on_departure(current)` if `current` is set and no departure is in progress, so the hook runs once even when it closes the machine itself. Every event handler returns `stm_state` without side effects once `closed` or `departing` is true.

### Resolver jobs

```c
enum job_state { JOB_FREE, JOB_QUEUED, JOB_RUNNING, JOB_DONE, JOB_READY };

struct job {
    enum job_state   state;
    uint32_t         generation;          /* starts at 1, bumped when the slot returns to FREE, skips 0 */
    uint32_t         next_free;           /* free-list link */
    bool             cancelled;
    selector_id      owner;
    char             host[256];
    char             port[6];
    struct timespec  submitted;           /* CLOCK_MONOTONIC, for latency_ms */
    struct resolver_result result;
};
```

| From | Event | To | Who |
|---|---|---|---|
| `FREE` | `resolver_submit` | `QUEUED` (FIFO work ring) | loop |
| `QUEUED` | worker pops | `RUNNING` | worker |
| `QUEUED` | `resolver_cancel` | `FREE` (removed from the ring) | loop |
| `RUNNING` | `resolver_cancel` | `RUNNING`, `cancelled = true` | loop |
| `RUNNING` | `getaddrinfo` returns | `DONE` (FIFO completion ring), then `selector_wake` | worker |
| `DONE` | `resolver_cancel` | `DONE`, `cancelled = true` | loop |
| `DONE` | drain, cancelled | `FREE`, `freeaddrinfo` | loop |
| `DONE` | drain, not cancelled | `READY`, `selector_notify_block(owner)` | loop |
| `READY` | `resolver_take` inside `handle_block` | `FREE`, caller owns `addrs` | loop |
| `READY` | `handle_block` returned without take, or `SELECTOR_STALE` | `FREE`, `freeaddrinfo` (+ warn on stale) | loop |

One mutex guards the work ring, the completion ring, `state` and `cancelled`; one condition variable wakes workers. A worker writes `result` only while `RUNNING`; the loop reads it only after taking the job off the completion ring under the mutex, so the mutex orders every access (TSan, criterion 58). Drain copies the completion ring into a preallocated loop-only array under the lock and processes it unlocked, so `handle_block` never runs with the lock held. Both rings hold slot indices and have the capacity of the slot array, so a completion can never overflow. A job id is `{slot, gen}`; a mismatched `gen` or a state other than the expected one returns `RESOLVER_STALE`. Generations start at 1 and skip 0 on wrap, so a zeroed id (a session that never submitted) never matches a live job.

Workers are created with every signal blocked (`pthread_sigmask` around `pthread_create`, then restored), so `SIGINT`/`SIGTERM` reach the loop thread.

### Log ring

A byte ring of `LOG_RING_SIZE` with head and tail. `log_emit` in ring mode appends a whole line or nothing; on failure it increments `dropped`. While `dropped` is non-zero, a line goes in only together with a `... warn: <n> log lines dropped` line placed before it; when the line fits but the pair does not, that line is dropped and counted too. The notice is formatted only after the line alone is known to fit. The first append into an empty ring calls `notify(ctx)`. `log_drain` writes the contiguous part from the tail, at most `PIPE_BUF` bytes, so a write to a pipe that `poll` reported writable does not block.

### Ownership

- A `buffer`'s memory belongs to the caller; the struct only points into it.
- `fd_handler` tables are static and outlive the selector; `data` belongs to the caller and is typically freed in `handle_close`.
- The selector owns its tables and the self-pipe, never caller descriptors.
- `struct addrinfo` belongs to the resolver until `resolver_take`, then to the caller.

## Failure handling

| Path | Result | Cleanup |
|---|---|---|
| `selector_new`: `calloc`, `pipe`, `fcntl` fails | NULL | Free whatever was allocated, close whichever pipe ends exist |
| `selector_register`: growth `realloc` fails | `SELECTOR_ENOMEM` | Old tables untouched; caller closes its fd |
| `selector_register`: fd < 0 / registered / handler missing for interest | `SELECTOR_IARGS` / `SELECTOR_FDINUSE` / `SELECTOR_IARGS` | Nothing changed |
| Calls on an unregistered or out-of-range fd | `SELECTOR_NOTREG` | Nothing touched |
| `poll` → `EINTR` | Poll again with timeout 0 and dispatch; `SELECTOR_SUCCESS`, no dispatch, if that is interrupted too | — |
| `poll` → other error (`ENOMEM`, `EINVAL`) | `SELECTOR_IO` | Caller (main) logs and shuts down |
| `POLLNVAL` on one registration | Logged at error | Unregistered; other registrations unaffected |
| Self-pipe write → `EAGAIN` | Ignored | A wake is already pending |
| Self-pipe read → `EAGAIN` | End of drain | — |
| Self-pipe read → other error | Logged at warn, end of drain | The wake handler still runs |
| `selector_notify_block` for an old generation | `SELECTOR_STALE` | Caller frees its own result |
| `selector_set_wake_handler` while a handler is set | `SELECTOR_IARGS` | Existing handler kept; `NULL` clears it first |
| stm handler missing or out-of-range next state | Logged at error, `error_state` | `on_departure`/`on_arrival` run as for any transition |
| `resolver_new`: allocation, `pthread_create` or signal-mask restore fails | NULL (a failed restore is logged) | Signal to and join the workers already started, free slots |
| `resolver_submit`: rings full | `RESOLVER_FULL` | None; the session replies `0x01` (NFR-012) |
| `resolver_submit`: `clock_gettime` fails | `RESOLVER_FULL` | None; the session replies `0x01` as for any lack of capacity |
| Drain: `selector_notify_block` → `SELECTOR_IARGS` (owner has no `handle_block`) | Warning logged | `freeaddrinfo`; the slot returns to `FREE` |
| `getaddrinfo` fails | `DONE` with `gai_error` (and `sys_errno` for `EAI_SYSTEM`), `addrs = NULL` | Session maps it to `0x04` (FR-007, 0003) |
| Client gone during resolution | `resolver_cancel` | Per the job table; exactly one `freeaddrinfo` |
| `resolver_destroy` with jobs in flight | Workers joined | `freeaddrinfo` for every `DONE`/`READY` job; no `handle_block` |
| `log_drain` → `EAGAIN`/`EINTR` | `LOG_DRAIN_MORE` | Bytes kept |
| `log_drain` → `EPIPE`/`EBADF`/other | `LOG_DRAIN_ERROR` | `logsink` detaches; ring discarded |
| Flush on normal detach fails | Rest of the ring and the drop count discarded | Descriptor flags still restored |
| Ring full | Line dropped, counted | Count reported in the next line |
| Direct-mode `write` short or failed | Rest of the line dropped | — |
| `cli_*` invalid input | `cli_status` | Output untouched |
| `netutil_sockaddr_format` with small buffer | Truncated, NUL-terminated, full length returned | — |

No function in these layers calls `abort` or `exit`. `assert` is used only for preconditions that no network or command-line input can reach (a NULL selector, a NULL key), and the behaviour tested in criteria 6, 32, 47 is the same in every profile.

## Decisions

- ADR-0002: rewritten, attributed derivatives; course files untouched (C-004, C-007).
- ADR-0003: `poll` plus self-pipe; the epoll/kqueue extension stays behind this API.
- ADR-0004: bounded pool, completion queue, cancellation flag; job ids and owner generations close the fd-reuse race the audit reproduced.
- ADR-0011: the SIGPIPE switch lives in `netutil.c`, the only file with `_DARWIN_C_SOURCE`.
- ADR-0017: per-registration deadlines in the selector, no timer module; `common/` and `core/` only.
- ADR-0020: one archive for both programs; the client never starts the resolver.
- ADR-0021: `handle_timeout` and `on_timeout` give each state its deadline.
- ADR-0010 pattern reused for the operational log ring. This spec makes the choice without a new ADR because it applies an existing decision to a second sink; if review disagrees, the alternative (direct `write` to stderr from the loop) needs an ADR accepting the blocking risk.
- Invalid state-machine transitions log and move to `error_state` in every profile, instead of the audit's "debug assertion": the same behaviour under `debug`, `asan` and `release` lets one test cover all profiles.

## Test plan

Unit tests with `check`, one binary per test file, all run by `make test` and under `make asan` (ASan + UBSan) on Linux and macOS, and under valgrind on Linux (NFR-016, NFR-018). The audit's reproduced defects are the first red tests.

- **buffer_test**: port the course boundary tests; table of compaction cases (empty, full, read at limit, one byte left, read == write mid-buffer); `*_adv` past the end returns false in a test built without asserts; `buffer_read` on empty; `buffer_write` on full; `buffer_init(NULL)`, `buffer_init(n = 0)`.
- **parser_test**: feed all 256 byte values to a parser using `parser_no_classes()` (ASan catches index 255); no-match after a match returns `PARSER_EVENT_NO_MATCH`; `parser_definition_valid` rejects each malformed shape; a small reference definition fed whole, byte by byte and in 100 seeded random splits gives identical event sequences.
- **netutil_test**: IPv4, IPv6, IPv4-mapped, NULL, `AF_UNIX`; every buffer size from 0 to full length + 1 under ASan, checking termination and return value; `netutil_parse_ip` accepts `1.2.3.4`, `::1`, `::ffff:1.2.3.4` and rejects `1.2.3`, `256.0.0.1`, `fe80::1%en0`, `""`, `example.org`; SIGPIPE test: configure the sending socket with `netutil_set_nosigpipe` before closing its socketpair peer, then verify that `send` with `NETUTIL_SEND_FLAGS` returns `EPIPE` with `SIGPIPE` left at its default action. On macOS repeat with send flags set to zero to exercise `SO_NOSIGPIPE` directly.
- **cli_test**: ports `0`, `1`, `65535`, `65536`, `-1`, `+1`, ` 1`, `1 `, `1x`, `""`, a 30-digit overflow, a valid port with `errno = ERANGE` preset; credentials with `:` in the password, empty user, empty password, 255 and 256 bytes, space, tab, `0x7F`, `0x80`; `argv` buffer unchanged after parsing.
- **log_test** (log writes to a pipe): format and level filtering; `log_level_parse` with valid names, `INFO`, `""`, `warning`; a message with `\n`, `\x1b` and `\x7f` sanitised; a 2000-byte message truncated to 512 with `...`; ring mode: no `write` happens during `log_emit` (pipe stays empty), notify fires once on empty → non-empty, overflow drops whole lines and reports the count, `log_drain` with a full non-blocking pipe returns `LOG_DRAIN_MORE` and loses nothing, `log_drain` on a pipe whose reader closed returns `LOG_DRAIN_ERROR` until the ring is discarded (SIGPIPE ignored in the test), odd-length lines wrapping the ring after a partial drain arrive whole and in order, a line that fits only without its drop report is dropped and counted.
- **selector_test** (socketpairs, pipes): `selector_new(0)` then register fd 2 (audit #1); `selector_set_interest(s, 900, …)` → `SELECTOR_NOTREG`; double register → `SELECTOR_FDINUSE`; `OP_READ` without `handle_read` → `SELECTOR_IARGS`; growth past 1024 descriptors after raising the soft `RLIMIT_NOFILE` to 2048 (skipped with a message when the hard limit is lower); a read handler that accepts/creates an fd above capacity (forcing `realloc`) and the old entry's write handler is not called on freed memory; a handler that closes fd *k*, then `dup`s to reuse *k* and registers it, and the new registration gets no event from that `poll`; `POLLHUP` with `OP_NOOP` does not spin (iteration count bounded over 50 ms); `POLLHUP` with `OP_READ` reaches `handle_read`; `POLLNVAL` (close without unregister) unregisters it and a second registration still works; `handle_close` count is exactly one through unregister, destroy, and destroy where one `handle_close` unregisters another fd; `selector_fd_set_nio` keeps `O_APPEND`; partial writes: a socketpair with `SO_SNDBUF` at the minimum, a writer that writes until `EAGAIN` under `OP_WRITE`, a reader on the other side, and 1 MiB arrives intact; fairness: two ready registrations each get one callback per iteration. `selector_new(SIZE_MAX)` returns NULL without allocating (capacity overflow). `SELECTOR_ENOMEM` from a failed growth with existing registrations intact (criterion 30) is covered by review and deferred: a test needs an allocator injection seam this spec does not define.
- **selector_wake_test**: `selector_wake` from a second thread and from a `SIGUSR1` handler makes one blocked `selector_select` run the wake handler once; 100 000 wakes on a full pipe keep `errno` and coalesce into one handler call; a second wake handler → `SELECTOR_IARGS` until cleared with `NULL`; `selector_notify_block` with a stale id returns `SELECTOR_STALE` and reaches only the live owner.
- **selector_timeout_test**: deadlines of 20 and 40 ms fire in order and once; 0 clears; a deadline re-armed from `handle_read` in the same iteration does not fire; an `OP_NOOP` registration's deadline fires; `selector_set_timeout` without `handle_timeout` → `SELECTOR_IARGS`; `poll` sleeps (no busy loop) when no deadline is set and nothing is ready (wake from another thread after 50 ms; iteration count is 1).
- **stm_test**: port the course test with `states_count = 3` and `initial` = the last state; `stm_init` rejections; `on_arrival` of the initial state runs on the first event; out-of-range return and missing handler go to `error_state` with an error logged; `stm_handler_timeout`; close twice runs `on_departure` once; close before any event runs no hook; `link_a.c` + `link_b.c` both include `stm.h` and every other header and link.
- **resolver_test** (also built with `make tsan`): `localhost` and a numeric host resolve; nonexistent `.invalid` name gives a non-zero `gai_error`; FIFO completion with one worker; queue full → `RESOLVER_FULL` (one worker blocked by a test hook, queue capacity 2); cancel in each state (`QUEUED`, `RUNNING`, `DONE` before drain) delivers nothing and frees once (valgrind and ASan leak checks); unregistering the owner without cancelling gives `SELECTOR_STALE`, a warning, and no leak; `handle_block` that does not call `resolver_take` leaks nothing; `resolver_take` twice → `RESOLVER_STALE`; `resolver_destroy` with queued and running jobs joins and frees; a `SIGUSR1` sent to the process lands on the loop thread. Blocking, ordering and failure cases use a `resolver_config.lookup` stub that waits on a test-owned condition variable and returns either an `EAI_*` code or the result of a real `getaddrinfo("127.0.0.1", …)` call, so `freeaddrinfo` stays valid on every path.
- **logsink_test**: attached to a selector with a pipe as fd, lines emitted from a handler arrive after the next iterations; a full pipe keeps the loop responsive; closing the reader detaches the sink; a normal detach onto a full pipe, interrupted by a signal, restores blocking mode and delivers every line plus the drop count; a normal detach after the reader closed discards and restores the flags; `POLLNVAL` discards and leaves ring mode.

Conformance, e2e and stress cover these modules indirectly through 0003, 0005 and 0006.
