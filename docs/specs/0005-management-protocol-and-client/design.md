# Management protocol and client: design

The contract is `docs/rfc/s5mp-v1.md` (S5MP/1). Numbers such as (c12) refer to the acceptance criteria in `requirements.md`. Interfaces from other specs use the names in `docs/specs/0002-event-loop-core/design.md` and `docs/specs/0004-access-and-accounting/design.md`.

## Modules touched

```text
src/common/s5mp.h                     protocol constants shared by server and client (header only)
src/common/version.h                  PROJECT_VERSION, printed by both -v and sent in the greeting
src/server/mgmt/mgmt_line.{c,h}       byte-stream line framer, 512-byte limit, discard to LF
src/server/mgmt/mgmt_parse.{c,h}      tokenizer and command grammar → struct mgmt_command
src/server/mgmt/mgmt_commands.{c,h}   (command, peer, ctx) → reply; body cursors
src/server/mgmt/mgmt_authlimit.{c,h}  LOGIN failure history per client address
src/server/mgmt/mgmt_wire.{c,h}       greeting, status line, dot-stuffing, body terminator
src/server/mgmt/mgmt_session.{c,h}    listener, fixed session pool, selector handlers, deadlines
src/server/main.c                     hands the management listener to mgmt_server_new (0003 owns the file)
src/client/ctl_args.{c,h}             option parsing, the only client module that knows letters (BR-010)
src/client/ctl_reply.{c,h}            byte-stream reply parser, dot-unstuffing
src/client/ctl_conn.{c,h}             the conversation on the selector, watch timer
src/client/main.c                     wiring, SIGINT handler, stdout/stderr sinks, exit status
tests/server/mgmt/*_test.c, tests/client/*_test.c, tools/conformance/test_mgmt_*.py
```

Dependencies follow ADR-0017: `mgmt/` uses `access/`, `core/` and `common/` and never includes `socks5/`. `client/` uses only `core/` and `common/`. `secret_wipe` lives in `common/secret.{c,h}` so the client can erase credentials without depending on server internals. The access secret header re-exports it for existing server callers. Only `mgmt_session` and `ctl_conn` do I/O. Everything else is a pure function over bytes and in-memory state, so it is unit-tested without sockets.

### `src/common/s5mp.h` and `version.h`

The client must not include server headers, and both sides need the same limits.

```c
#define S5MP_VERSION_TOKEN   "S5MP/1"
#define S5MP_DEFAULT_PORT    8080
#define S5MP_LINE_MAX        512   /* request line, terminator included (RFC §2) */
#define S5MP_REPLY_TEXT_MAX  1024  /* reply line after dot-stuffing, CRLF excluded (c41) */
#define S5MP_BODY_LINES_MAX  1000
#define S5MP_CRED_MAX        255   /* username and password */

#define PROJECT_VERSION "1.0.0"    /* version.h */
```

`0003`'s option module prints `PROJECT_VERSION` for `socks5d -v`; `ctl_args` does the same for `socks5ctl -v` (c2, c46).

### `mgmt_line`: framer

```c
enum mgmt_line_event { MGMT_LINE_NEED_MORE, MGMT_LINE_READY, MGMT_LINE_TOO_LONG };

struct mgmt_line {
    char   data[S5MP_LINE_MAX];  /* bytes before LF, a trailing CR included until READY */
    size_t len;
    bool   discarding;           /* after TOO_LONG, until the next LF */
    bool   ready;                /* preserve the completed slice until the next feed */
};

void mgmt_line_init(struct mgmt_line *l);
/* Consumes bytes from in until a line completes, the line overflows, or in is empty. */
enum mgmt_line_event mgmt_line_feed(struct mgmt_line *l, buffer *in);
/* After READY: the content with one trailing CR removed. Valid until the next feed. */
const char *mgmt_line_text(const struct mgmt_line *l, size_t *len);
void mgmt_line_wipe(struct mgmt_line *l);   /* clear the entire line buffer (c39) */
```

At most 511 bytes are stored; a 512th byte that is not LF means the line cannot fit in 512 bytes with its LF (c12). `TOO_LONG` is returned once per oversized line, at detection, so the error is queued in order with replies to earlier lines (c17). The framer does not interpret CR or NUL inside a line; `mgmt_parse` rejects them (c13). The standalone framer overwrites its storage through volatile byte writes. T4 connects credential cleanup to `secret_wipe` when it wires the session (c39).

### `mgmt_parse`: grammar

One static read-only table describes every command: keyword, optional subkeyword, minimum and maximum argument count, whether the last argument is rest-of-line, and whether it is allowed before `LOGIN`.

```c
enum mgmt_cmd_kind {
    MGMT_CMD_LOGIN, MGMT_CMD_HELP, MGMT_CMD_QUIT, MGMT_CMD_METRICS, MGMT_CMD_METRICS_USERS,
    MGMT_CMD_USERS, MGMT_CMD_USER_ADD, MGMT_CMD_USER_DEL, MGMT_CMD_USER_PASSWD,
    MGMT_CMD_USER_ROLE, MGMT_CMD_SETTINGS, MGMT_CMD_GET, MGMT_CMD_SET, MGMT_CMD_LOG,
    MGMT_CMD_CREDS,
};

struct mgmt_slice { const char *ptr; size_t len; };

struct mgmt_command {
    enum mgmt_cmd_kind kind;
    bool               arity_ok;  /* false → SYNTAX, reported after the state check (c16) */
    size_t             argc;      /* total arguments, possibly larger than argv */
    struct mgmt_slice  argv[3];   /* first three slices into the line buffer */
};

enum mgmt_parse_result { MGMT_PARSE_OK, MGMT_PARSE_UNKNOWN, MGMT_PARSE_SYNTAX };

/* SYNTAX means the line itself is bad: empty, only spaces, NUL, or CR inside (c13). */
enum mgmt_parse_result mgmt_parse(const char *line, size_t len, struct mgmt_command *out);
bool mgmt_command_allowed_before_login(enum mgmt_cmd_kind kind);
```

Keywords compare with an ASCII-only case fold, never `<ctype.h>` on a signed `char`. Tokens split on runs of spaces; a rest-of-line slice starts one byte after the space that ends the previous token and runs to the end of the line (c15). Setting names stay as slices for case-insensitive lookup through `settings_lookup` in T5. The standalone `METRICS` command retains its extra arguments for the arity check when the second token does not match `USERS`. The `USER` keyword requires a recognized subcommand. The executor treats the reserved `CREDS` command as unknown in D1.

### `mgmt_commands`: execution

```c
enum mgmt_code {
    MGMT_OK, MGMT_E_AUTH, MGMT_E_STATE, MGMT_E_SYNTAX, MGMT_E_UNKNOWN, MGMT_E_INVALID,
    MGMT_E_NOTFOUND, MGMT_E_EXISTS, MGMT_E_DENIED, MGMT_E_LIMIT, MGMT_E_INTERNAL,
};
const char *mgmt_code_name(enum mgmt_code c);          /* "AUTH", "STATE", ... */

enum mgmt_body {
    MGMT_BODY_NONE, MGMT_BODY_HELP, MGMT_BODY_METRICS, MGMT_BODY_METRICS_USERS,
    MGMT_BODY_USERS, MGMT_BODY_SETTINGS, MGMT_BODY_LOG,
};

enum mgmt_event { MGMT_EVENT_NONE, MGMT_EVENT_LOGIN_OK, MGMT_EVENT_LOGIN_FAILED };

struct mgmt_reply {
    enum mgmt_code  code;
    char            text[256];          /* after "+OK " or "-ERR CODE "; never a password */
    enum mgmt_body  body;
    union {
        size_t index;                                            /* HELP, METRICS, SETTINGS */
        struct { uint8_t after[S5MP_CRED_MAX]; size_t after_len; } users;  /* sorted walk */
        struct { uint64_t next, end; } log;                      /* access-log sequence range */
    } cursor;
    struct metric_value metrics[METRICS_COUNT];  /* METRICS: one snapshot at execute (c28) */
    unsigned        delay_ms;           /* LOGIN failure delay (c22) */
    bool            close_after;        /* QUIT, last failure (c23, c27) */
    enum mgmt_event event;              /* read by mgmt_session for the operational log */
};

struct mgmt_peer {                      /* per management session, owned by mgmt_session */
    bool                    authenticated;
    uint8_t                 user[S5MP_CRED_MAX];
    size_t                  user_len;
    unsigned                auth_failures;
    struct sockaddr_storage addr;
    struct access_session   access;     /* kind ACCESS_SESSION_MGMT, revoke set by mgmt_session */
};

struct mgmt_ctx {                       /* process state: access/ objects plus the limiter */
    struct users          *users;
    struct settings       *settings;
    struct metrics        *metrics;
    struct accesslog      *accesslog;
    struct mgmt_authlimit *authlimit;
    const struct mgmt_config *config;
    struct timespec        now;         /* CLOCK_MONOTONIC, set by the caller before each call */
};

void mgmt_execute(const struct mgmt_command *cmd, struct mgmt_peer *peer,
                  struct mgmt_ctx *ctx, struct mgmt_reply *out);
void mgmt_reply_error(struct mgmt_reply *out, enum mgmt_code code, const char *text);
/* Next body line, without dot-stuffing or CRLF. Returns false when the body is done. */
bool mgmt_reply_next(struct mgmt_reply *r, const struct mgmt_ctx *ctx,
                     char *buf, size_t cap, size_t *len);
```

`mgmt_execute` is the seam the unit tests drive. It changes shared state only through `access/` calls and does no I/O. Its order is fixed (c16): state check, then `arity_ok`, then argument validation (`users_valid_name`, `users_valid_password`, `users_parse_role`, `settings_lookup`, `cli_parse_uint` for `LOG`), then the `access/` call. The mapping from `access/` results is one-to-one:

| `access/` result | Reply |
|---|---|
| `USERS_OK`, `SETTINGS_OK` | `+OK` with the RFC text |
| `USERS_INVALID`, `SETTINGS_INVALID` | `-ERR INVALID` |
| `USERS_EXISTS` | `-ERR EXISTS` |
| `USERS_NOTFOUND` | `-ERR NOTFOUND` |
| `USERS_DENIED` | `-ERR DENIED` |
| `USERS_LIMIT` | `-ERR LIMIT` |
| `SETTINGS_UNKNOWN` (or `settings_lookup` false) | `-ERR UNKNOWN` |

`LOGIN`: `users_authenticate` (constant work for unknown names, 0004 criterion 4), then `users_entry_role == USER_ROLE_ADMIN`. On success the peer copies the username and calls `users_attach(users, entry, &peer->access)`. On any failure: `peer->auth_failures++`, `metrics_mgmt_auth_failure`, `accesslog_append` with `outcome = ACCESS_OUTCOME_AUTH_FAIL`, `requested.kind = ACCESS_DEST_NONE`, the client address, and the username only when `users_valid_name` accepts it (c21); `delay_ms = mgmt_authlimit_fail(...) × auth_delay_unit_ms`; `close_after` on the `max_auth_failures`-th failure (c23).

`USER DEL` passes the peer's username as `actor` and `settings_bool(SETTING_KEEP_SESSIONS_ON_DELETE)` as `keep_socks_sessions`; the store enforces self-delete and last-admin (FR-033) and returns the revoked count for the reply text (c32).

Body cursors read state at pull time, so a slow reader never pins anything beyond the session (c42):

- `HELP`: index into a static synopsis table. `SETTINGS`: index over `enum setting_id`, `settings_name` and `settings_render`.
- `METRICS`: the `metric_value` array copied at execute time by `metrics_snapshot`, walked by index.
- `USERS`, `METRICS USERS`: `users_next(users, after, after_len, &info)`, then the cursor stores `info.name`. "Smallest name after the last one sent" never repeats or reorders a line when users change mid-walk (c30).
- `LOG`: at execute time `end = accesslog_end()` and `next = accesslog_first(n)`; the status text is `<end − next> records`. When `accesslog_get(next)` returns false the record was overwritten, and the cursor jumps to `max(next + 1, accesslog_first(SIZE_MAX))` (c37). Records appended later are not included.

### `mgmt_authlimit`

```c
#define MGMT_AUTHLIMIT_SLOTS      64
#define MGMT_AUTHLIMIT_HISTORY    10       /* caps the delay at 10 units (c22) */
#define MGMT_AUTHLIMIT_WINDOW_MS  60000u

struct mgmt_authlimit_slot {
    bool     used;
    uint8_t  family;                       /* AF_INET or AF_INET6 */
    uint8_t  addr[16];                     /* IPv4-mapped IPv6 stored as IPv4 */
    uint8_t  count, head;                  /* ring of failure times */
    uint64_t fail_ms[MGMT_AUTHLIMIT_HISTORY];
};
struct mgmt_authlimit { struct mgmt_authlimit_slot slot[MGMT_AUTHLIMIT_SLOTS]; };

void     mgmt_authlimit_init(struct mgmt_authlimit *a);
/* Records a failure; returns how many earlier failures from addr fall inside the window. */
unsigned mgmt_authlimit_fail(struct mgmt_authlimit *a, const struct sockaddr *addr, uint64_t now_ms);
```

A full table evicts the slot whose newest failure is oldest. Successful logins do not clear history; the 60 s window does.

### `mgmt_wire`

```c
/* Each appends to out and returns false, writing nothing, if out lacks room. */
bool mgmt_wire_greeting(buffer *out);                                   /* uses PROJECT_VERSION */
bool mgmt_wire_status(buffer *out, const struct mgmt_reply *r);
bool mgmt_wire_body_line(buffer *out, const char *line, size_t len);    /* dot-stuff + CRLF */
bool mgmt_wire_body_end(buffer *out);
```

`mgmt_wire_body_line` replaces any CR, LF or NUL with `?` as defence in depth; inputs validated per NFR-013 never produce one. The session appends a line only when `out` has at least `S5MP_REPLY_TEXT_MAX + 2` bytes free, which is what bounds every reply line (c41).

### `mgmt_session`: listener and sessions

```c
struct mgmt_config {
    unsigned max_sessions;        /* 32 (c3) */
    unsigned max_auth_failures;   /* 3, NFR-014 */
    unsigned auth_delay_unit_ms;  /* 1000 */
    unsigned close_timeout_ms;    /* 5000 (c6) */
    unsigned idle_timeout_ms;     /* 0 = read mgmt-idle-timeout at every arm; tests set it */
};
struct mgmt_server;
struct mgmt_deps {                /* the access/ objects (0004 struct access fields) */
    struct users *users; struct settings *settings;
    struct metrics *metrics; struct accesslog *accesslog;
};

void mgmt_config_defaults(struct mgmt_config *cfg);
/* Takes ownership of a bound, listening, non-blocking listen_fd and registers it (c1).
 * NULL on failure, with listen_fd left open for the caller. */
struct mgmt_server *mgmt_server_new(fd_selector s, int listen_fd,
                                    const struct mgmt_config *cfg, const struct mgmt_deps *deps);
/* Unregisters every session, then the listener; each release runs in handle_close (c9). */
void mgmt_server_free(struct mgmt_server *srv);
```

`socks5d`'s `main` (0003) binds the management address from `-L`/`-P` (defaults `127.0.0.1`, 8080), logs the plaintext warning when it is not loopback, calls `mgmt_server_new` after `access_init` with the `struct access` members as `mgmt_deps`, and calls `mgmt_server_free` on `SIGINT`/`SIGTERM` before draining the access log.

### Client modules

```c
/* ctl_args.h: getopt("hvL:P:u:w:"): the course args.c letters that apply, plus -w (BR-010) */
enum ctl_action { CTL_RUN, CTL_HELP, CTL_VERSION };
struct ctl_args {
    enum ctl_action         action;
    struct sockaddr_storage addr;               /* netutil_parse_ip: numeric only (c48) */
    socklen_t               addr_len;
    struct cli_credentials  cred;               /* cli_parse_credentials, or the environment */
    unsigned                watch_s;            /* 0 = off, else 1..3600 (c52) */
    char                    line[S5MP_LINE_MAX - 2];  /* joined operands, no CRLF */
    size_t                  line_len;
};
/* 0 on success; -1 with a message in err that never contains the password. */
int  ctl_args_parse(int argc, char *argv[], const char *(*env)(const char *),
                    struct ctl_args *out, char *err, size_t errcap);
bool ctl_command_multiline(const char *line, size_t len);  /* HELP METRICS USERS SETTINGS LOG */

/* ctl_reply.h: byte-stream reply parser */
enum ctl_reply_event { CTL_REPLY_NEED_MORE, CTL_REPLY_STATUS, CTL_REPLY_LINE, CTL_REPLY_END,
                       CTL_REPLY_ERROR };
struct ctl_reply {
    bool   multiline_if_ok, ok, in_body, done;
    char   line[S5MP_REPLY_TEXT_MAX + 1];
    size_t len;
};
void ctl_reply_start(struct ctl_reply *r, bool multiline_if_ok);
/* STATUS: text after "+OK"/"-ERR" and one space; LINE: one unstuffed body line; END after "."
 * or after a single-line reply; ERROR on an overlong line, NUL, or a status not +OK/-ERR. */
enum ctl_reply_event ctl_reply_feed(struct ctl_reply *r, buffer *in,
                                    const char **text, size_t *len);

/* ctl_conn.h */
enum ctl_exit { CTL_EXIT_OK = 0, CTL_EXIT_ERR = 1, CTL_EXIT_USAGE = 2, CTL_EXIT_CONN = 3 };
struct ctl_sink {
    void (*out)(void *ctx, const char *line, size_t len);
    void (*err)(void *ctx, const char *line, size_t len);
    void *ctx;
};
struct ctl_conn_params {
    struct ctl_args       *args;              /* cred and the LOGIN line wiped after send (c55) */
    unsigned               step_timeout_ms;   /* 10000 (c51) */
    struct ctl_sink        sink;
    volatile sig_atomic_t *stop;              /* set by the SIGINT handler (c52) */
};
enum ctl_exit ctl_conn_run(fd_selector s, const struct ctl_conn_params *p);
```

`ctl_args_parse` builds the `LOGIN` line length from the credentials and rejects it above 510 bytes (c48). In watch mode `main.c` installs a `SIGINT` handler with `sigaction` that sets `*stop` and calls `selector_wake` (signal-safe, 0002). The sinks write with stdio, one line per call (c54).

## Data and state

### Session

Sessions live in a pool of `max_sessions` slots allocated once by `mgmt_server_new`; accepting never allocates (c3, NFR-003). Nothing in a slot is shared with another slot or with `socks5/` (c44).

```c
enum mgmt_state { MGMT_OPEN, MGMT_DELAYING, MGMT_CLOSING, MGMT_LINGER, MGMT_DONE };

struct mgmt_session {
    bool                used;
    int                 fd;
    enum mgmt_state     state;
    struct mgmt_peer    peer;
    struct mgmt_line    line;
    buffer              in, out;
    uint8_t             in_raw[1024], out_raw[4096];
    struct mgmt_reply   reply;
    bool                reply_active;    /* status queued, body not finished */
    bool                executing;       /* inside mgmt_execute: a revoke now is self-inflicted */
    bool                revoked;         /* set by the access_session revoke callback (c25) */
    bool                peer_eof;
    uint64_t            close_deadline_ms;
    struct mgmt_server *srv;
};
```

A slot is about 7 KiB, so the pool is about 230 KiB.

| State | Interest | Deadline | Leaves when |
|---|---|---|---|
| `OPEN` | write while `out` has data; read while `in` has room, no `peer_eof`, not revoked | idle, re-armed on every read or write that moved a byte (c5) | `close_after` or `revoked` reply drained → `CLOSING`; failed `LOGIN` with a delay → `DELAYING`; EOF with nothing left to answer → `CLOSING`; idle → idle error if possible, `CLOSING`; hard error → `DONE` |
| `DELAYING` | none | the delay (≤ 10 s, below the 10 s minimum idle timeout) | deadline → queue the held reply, `OPEN` |
| `CLOSING` | write | `close_timeout_ms` from entry, shared with `LINGER` | `out` drained → `shutdown(SHUT_WR)`, `LINGER`; deadline or error → `DONE` |
| `LINGER` | read, discarded | the same deadline | EOF, error or deadline → `DONE` |
| `DONE` | — | — | `selector_unregister_fd` → `handle_close` |

The greeting is queued in `out` on accept, so `OPEN` starts with write interest (c2). After every read, write and timeout in `OPEN` one pump function runs:

1. While a reply is active and `out` has room for a full line, append the next body line; after the last, append `.` and clear `reply_active`.
2. If no reply is active and the session is revoked: append `-ERR AUTH revoked` unless the revoking command was this session's own, then `CLOSING` (c25).
3. While no reply is active and `out` has room for a full line, feed `in` to the framer. `READY` → `mgmt_parse`, `mgmt_execute`, `mgmt_line_wipe` for password commands, log `reply.event`, append the status line, set `reply_active` if a body follows. `TOO_LONG` → append `-ERR SYNTAX line too long`. A delay → hold the reply, `DELAYING`. `close_after` → stop taking lines.
4. Set interest and the deadline from the table.

Only one reply is in progress at a time, so pipelined lines wait in `in` and replies keep their order (c17). When `in` fills, read interest drops and TCP flow control pushes back on the peer (c42).

The `access_session` revoke callback, which the store calls from inside another session's `USER DEL` or `USER ROLE`, or from this session's own `USER ROLE`, only sets `revoked` and, if the session is idle in `OPEN`, re-runs its pump. It never frees the slot, because the store may still be iterating (0004 design, "Operation rules"). `handle_close` calls `users_detach` (a no-op once revoked).

`handle_close` is the only place that closes a session fd, frees a slot, calls `metrics_mgmt_session_closed` and `metrics_fd_closed`, and wipes the line buffer. Every other path goes through `selector_unregister_fd`, which makes release exactly-once (NFR-017).

### Listener

`mgmt_server` holds the listening fd, the pool, the `mgmt_authlimit`, the `mgmt_ctx` and the config. Its `handle_read` accepts until `EAGAIN` or 16 connections per call, so one burst cannot starve the loop. Each accepted fd gets `selector_fd_set_nio`, `FD_CLOEXEC` and `netutil_set_nosigpipe`; writes use `NETUTIL_SEND_FLAGS`. With no free slot the fd is closed at once (c3). `EMFILE`/`ENFILE` sets the listener's interest to `OP_NOOP` with a 1 s `selector_set_timeout`; the timeout, or any session reaching `DONE`, restores `OP_READ` (c4). The listener and every session call `metrics_fd_opened`/`metrics_fd_closed` (c10).

### Client conversation

```text
CONNECTING ─► GREETING ─► LOGIN ─► COMMAND ─► QUIT ─► DONE
                                     │  ▲
                        (-w) reply ok ▼  │ tick
                                   WAITING
```

Each step writes its line under write interest, then reads its reply under read interest, with a `step_timeout_ms` deadline. `WAITING` has `OP_NOOP` and a `watch_s` deadline. `CONNECTING` is a non-blocking `connect`: `EINPROGRESS`, write interest, then `getsockopt(SO_ERROR)` (c53). In `COMMAND` a `-ERR` ends with `CTL_EXIT_ERR`; in `GREETING` a token other than `S5MP/1` ends with `CTL_EXIT_CONN` (c49). The outcome of the `QUIT` step never changes the exit status. With `*stop` set the client finishes the reply in progress, then goes to `QUIT` (c52). Buffers live in `ctl_conn_run`'s frame: `in` 4096 bytes, `out` 1024 bytes.

## Failure handling

| Failure | Handling | Cleanup |
|---|---|---|
| `read` returns 0 | `peer_eof`; answer the complete lines; drop a partial line (c7) | through `CLOSING` |
| `EAGAIN`, `EWOULDBLOCK`, `EINTR` | keep the state; wait for the next readiness | none |
| `ECONNRESET`, `EPIPE`, other read or write errors | `DONE` at once (c8) | `handle_close` |
| Idle deadline | the idle error only if no reply is active and `out` has room (c5) | through `CLOSING` |
| `CLOSING`/`LINGER` deadline | `DONE` | `handle_close` |
| No free slot | close the accepted fd | the fd only |
| `accept` `EMFILE`/`ENFILE` | pause the listener 1 s (c4) | none |
| `accept` `ECONNABORTED`, `EINTR` | continue the accept loop | none |
| `selector_register` fails for a session | `log_emit(LOG_LEVEL_ERROR, …)`, close the fd, free the slot | fd and slot |
| `mgmt_server_new` fails | returns NULL with nothing registered and the pool freed; `main` exits non-zero | pool |
| An `access/` call returns a result outside the mapping table | `-ERR INTERNAL`, logged at `error` | none |
| Session revoked | `revoked` flag; finish, notify, close (c25) | through `CLOSING`; `users_detach` no-op |
| Shutdown | `mgmt_server_free` unregisters every used slot, then the listener | `handle_close` per fd; pool freed last |
| Client: refused, timeout, malformed reply, early EOF | message on stderr, `CTL_EXIT_CONN` (c51) | socket unregistered and closed once; `selector_destroy` |
| Client: `SIGINT` outside watch mode | default action; nothing to flush | the kernel closes the socket |

## Decisions

- ADR-0006 (text protocol), ADR-0007 (roles, loopback, brute-force limits, isolation), ADR-0017 (pure commands; only `mgmt_session` does I/O), ADR-0020 (client on the selector, numeric addresses), ADR-0011 (`SIGPIPE` hidden in `netutil`), ADR-0003 (deadlines on the selector, no timer module).
- **Hand-written framer, not the parser engine.** ADR-0006 expected the management parser to reuse the course parser engine. Line framing needs a byte counter and a copy into a fixed buffer, which the engine's three-byte events do not carry; the framer is about 60 lines. The ADR's decision stands; T10 updates its consequence line.
- **Reply lines may reach 1024 bytes before CRLF.** The RFC's 512-byte limit cannot hold the longest access record (255-byte username, 255-byte domain, two bracketed IPv6 addresses: about 720 bytes, up to `ACCESSLOG_LINE_MAX` with 0004's `\xHH` escaping). The 512 limit stays for request lines. T10 writes the reply limit into RFC §2.
- **The request-line limit bounds credentials together.** `LOGIN` with a 255-byte username and a 255-byte password is 519 bytes with CRLF. The line limit wins: the server answers `-ERR SYNTAX line too long`, and `socks5ctl` refuses before connecting. T10 documents the combined bound in RFC §2 and §3.2.
- **Multi-line replies are known by command.** The status line does not say whether a body follows. `-ERR` is always single-line; `+OK` to `HELP`, `METRICS`, `METRICS USERS`, `USERS`, `SETTINGS` and `LOG` always has a body. T10 adds this to RFC §2.1 and §4, and adds `METRICS USERS` to the command table.
- **Error-check order** UNKNOWN → STATE → SYNTAX → INVALID (c16): an unauthenticated peer learns nothing about argument syntax.
- **Brute-force numbers.** The per-session failure limit is a `mgmt_config` field (default 3), not a runtime setting, because RFC §6 lists none (0004 leaves the constant to this spec); a startup option waits on BR-010. The delay is capped at 10 s by a 10-entry history per address over 64 addresses, so the limiter's memory is fixed.
- **Revocation is pushed by the store.** 0004 revokes management sessions on delete and on demotion through `struct access_session`. The session ends instead of re-checking the role on every command, and an idle revoked session gets one unsolicited `-ERR AUTH revoked`, like the RFC's idle-timeout notice.
- **At most 32 management sessions**, from a pool allocated at startup. The 33rd is accepted and closed, as max-clients does for SOCKS (NFR-009).
- **Management `LOGIN` failures are access records** (FR-042): the glossary's **authentication** covers management sessions. 0004's `auth-fail` outcome already fits.
- **Client output uses stdio.** FR-055 and C-005 cover socket I/O. `O_NONBLOCK` on stdout would change the file status flags the client shares with its parent shell (the problem 0004's access-log attach works around), so the client writes stdout and stderr with stdio, one line at a time.
- **Client exit codes** 0 (`+OK`), 1 (`-ERR`), 2 (usage), 3 (connection or protocol). RFC §8 lists only 0 and 1; T10 adds 2 and 3.

No new ADR: none of these reverses a recorded decision.

## Test plan

### Unit tests (`check`, `tests/server/mgmt/`, `tests/client/`)

- `mgmt_line_test`: every case fed whole, byte by byte and in random splits (seeded, the seed printed on failure). LF and CRLF; 510 + CRLF and 511 + LF accepted; 511 + CRLF and 512 + LF rejected; CR as byte 511 followed by LF; discard across several feeds; the line after a discard parsed normally; `mgmt_line_wipe` leaves zeros.
- `mgmt_parse_test`: every grammar row with minimum, maximum and one-too-many arguments; case folding of keywords only; space runs; rest-of-line with leading, inner and trailing spaces; empty line, spaces only, NUL, bare CR.
- `mgmt_commands_test`: real 0004 `users`, `settings`, `metrics` and `accesslog` in memory, with an injected clock. Every command in both states; every RFC §2.2 code at least once (`INTERNAL` through a result-mapping fixture); the same `-ERR AUTH` text for the five `LOGIN` failure causes; failure count, delay and `close_after` for the first, second and third failures; the `auth-fail` access record with and without a valid username; last-admin and self-delete; the `SET` table from the edge cases; `LOG` bounds; `CREDS`; no reply text contains a password (every reply the suite produces is searched).
- `mgmt_reply_test`: `METRICS` order and snapshot; `USERS` sorted with additions and deletions between pulls; `LOG` with records overwritten mid-walk; `LOG 1000` on a full ring yields exactly 1000 lines.
- `mgmt_authlimit_test`: 0 to 10 earlier failures; expiry at 60 000 ms; IPv4 and IPv4-mapped IPv6 share a slot; eviction order when full.
- `mgmt_wire_test`: dot-stuffing of `.`, `..`, `.x`; the terminator; a 1024-byte record line fits; CR/LF/NUL replacement; no partial append when out lacks room.
- `mgmt_session_test`: real selector, a loopback listener for the accept paths and `socketpair` for the rest, with short `idle_timeout_ms`, `auth_delay_unit_ms` and `close_timeout_ms`. Greeting first; pipelined commands in one write; a byte-by-byte client; `SO_SNDBUF` at its minimum with a slow reader through `LOG 1000` (partial writes, every byte in order); a peer that never reads (idle close while a second session on the same selector is answered); EOF after pipelining; reset mid-reply; a delay that does not hold up a second session; `QUIT` with lines queued behind it; revocation of an idle session, of a session mid-reply, and self-demotion; the 33rd connection; `mgmt_server_free` with sessions in every state; `mgmt_sessions_current` and `fds_in_use` after each.
- `ctl_args_test`: each case runs in its own forked `check` process, so `getopt` state is fresh. Credential precedence and splitting; numeric address and port; `-w` range and conflict with operands; operand joining; CR/LF in operands; the 510-byte limits; no error message contains the password.
- `ctl_reply_test`: single- and multi-line; `-ERR` ends at once; dot-unstuffing; LF-only replies; an overlong line; a status that is neither `+OK` nor `-ERR`; every case byte by byte.
- `ctl_conn_test`: real selector against a scripted fake server on a loopback listener in the same process: happy path, `-ERR`, bad greeting, a server that never greets (step timeout), a server that closes mid-body, watch mode with `*stop` set after two ticks.

All suites run under `make asan` and valgrind in CI (NFR-016).

### Conformance (`tools/conformance/test_mgmt_*.py`, raw sockets against a running `socks5d`, 0001 harness)

- Greeting; `LOGIN` success and failure; the third failure closes; from one address the second failure takes ≥ 1 s and the third ≥ 2 s.
- Line limits and discard-to-LF in every chunking mode.
- Every command's happy path and every error code over the wire; dot-stuffing with a user named `.`.
- Idle timeout with `SET mgmt-idle-timeout 10`.
- The 33rd connection is closed without a greeting.
- Isolation (NFR-006, NFR-015): one management client requests `LOG 1000` and never reads, while a second management client and SOCKS echo sessions stay within the NFR-025 echo bound.
- `test_mgmt_rfc_examples.py` reads the `text` blocks of RFC §3.1 and §7, replays every `C:` line and compares every `S:` line byte for byte, with the version token masked and access-record lines matched against the ADR-0010 field pattern (c56).

### End to end (`tools/conformance/e2e/`, 0001/T5)

`socks5ctl` scripted against a running `socks5d`: every command; exit codes 0, 1, 2 and 3; credentials from `-u` and from `S5MP_USER`/`S5MP_PASS`; `USER DEL` of a user with an open `curl --socks5-hostname` transfer answers `closed 1 sessions` and the transfer ends; `-w 1` gets `SIGINT` after about 3 s and has printed three metric blocks and exits 0.
