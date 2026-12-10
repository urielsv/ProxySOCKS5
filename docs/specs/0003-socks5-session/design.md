# SOCKS5 session: design

## Modules touched

All new. Paths follow ADR-0017; tests mirror them under `tests/server/`. Public symbols carry the module prefix; everything else is `static`.

| Module | Job | Why the seam sits here |
|---|---|---|
| `socks5/hello` | Method negotiation parser, method choice, `05 XX` answer | Pure bytes → result; tested without sockets (FR-009, FR-011) |
| `socks5/auth` | RFC 1929 parser, `01 XX` answer, password wipe | Same; the only holder of the received password (FR-010, NFR-011) |
| `socks5/request` | Request parser, reply marshalling | Same; one place builds every reply (FR-007, FR-011, FR-015) |
| `socks5/dest` | Destination validation, IP literals, IPv4-mapped normalisation, loopback and own-listener policy | Pure functions over addresses, shared by the request path and every attempt (FR-013, FR-016) |
| `socks5/connector` | Sequential non-blocking attempts, failure tally, errno → reply | Owns the one attempt socket at a time and its deadline (FR-006, FR-007, ADR-0018) |
| `socks5/relay` | Two-way copy, half-close, backpressure, dissector tap | Operates on two descriptors and two buffers; testable over socketpairs without the state machine (NFR-007, ADR-0022) |
| `socks5/session` | Per-session `stm`, deadlines, lingering close, accounting call sites, teardown | The only code that sequences the phases (ADR-0021) |
| `socks5/server` | SOCKS listeners, accept, max-clients, `EMFILE` pause, live-session list | Separates "how many sessions" from "what one session does" (NFR-009, NFR-010) |
| `dissect/dissect` | ADR-0022 interface and the empty registry | Lets D2 add POP3 without touching the relay (BR-011) |
| `server/options` | `getopt` table for `socks5d` | Only module that knows option letters (BR-010) |
| `server/listen` | Listening sockets and `RLIMIT_NOFILE` | Socket options and the descriptor budget, testable apart from `main` (NFR-002, NFR-009) |
| `server/main.c` | Wiring, signals, shutdown sequence | ADR-0017's top layer |

Derived files keep attribution (C-004, C-007): `session.c` and `server.c` name `reference/course-material/example/socks5nio.c`, `main.c` names `example/main.c`, `options.c` names `args/args.c`, all by Juan F. Codagnone, rewritten by the ProxySOCKS5 team. `hello`, `auth` and `request` have no course original (patch 0002 is missing; course-module audit).

### Interfaces consumed

| From | Used |
|---|---|
| 0002 `common/buffer` | `buffer`, `buffer_init`, `buffer_{read,write}_{ptr,adv}`, `buffer_read`, `buffer_can_{read,write}`, `buffer_compact`, `buffer_reset` |
| 0002 `common/netutil` | `netutil_parse_ip`, `netutil_set_nosigpipe`, `NETUTIL_SEND_FLAGS`, `netutil_sockaddr_format` (log lines) |
| 0002 `common/cli`, `common/log` | `cli_parse_port`, `cli_strerror`; `log_init`, `log_emit` |
| 0002 `core/selector` | `selector_new`, `selector_register` (with `selector_id`), `selector_unregister_fd`, `selector_set_interest[_key]`, `selector_set_timeout` (relative ms, one-shot, 0 clears), `selector_select`, `selector_wake`, `selector_fd_set_nio`, `fd_handler` with `handle_timeout`; `OP_NOOP` registrations get no events |
| 0002 `core/stm` | `state_definition` with `on_timeout`, `error_state`, `stm_handler_{read,write,block,timeout,close}` |
| 0002 `core/resolver`, `core/logsink` | `resolver_new`, `resolver_submit` (owner `selector_id`), `resolver_take` inside `handle_block`, `resolver_cancel`, `resolver_destroy`; `logsink_attach`/`detach` |
| 0004 `access/*` | `struct access` (`access_init`, `access_destroy`), `seed_apply`, `users_authenticate`, `users_attach`, `users_detach`, `users_add_bytes`, `struct access_session` with `revoke`, `settings_uint`, `settings_bool`, `settings_set_socks_nonloopback`, the `metrics_*` event functions, `struct access_record`, `accesslog_append`, `accesslog_attach`, `accesslog_pending`, `accesslog_detach`, `credlog.h` |
| 0005 `mgmt/server`, `common/version.h` | `mgmt_config_defaults`, `mgmt_server_new` (takes a bound, listening, non-blocking descriptor), `mgmt_server_free`; `PROJECT_VERSION` |

### `socks5/hello.h`

```c
#include <stdbool.h>
#include <stdint.h>
#include "common/buffer.h"

#define HELLO_METHOD_NOAUTH   0x00
#define HELLO_METHOD_USERPASS 0x02
#define HELLO_METHOD_NONE     0xFF

enum hello_state { HELLO_VERSION, HELLO_NMETHODS, HELLO_METHODS, HELLO_DONE, HELLO_ERROR };

struct hello_parser {
    enum hello_state state;
    uint8_t remaining;                  /* methods still to read */
    bool offers_noauth, offers_userpass;
    bool started;                       /* at least one byte fed */
};

void             hello_parser_init(struct hello_parser *p);
enum hello_state hello_parser_feed(struct hello_parser *p, uint8_t b);
enum hello_state hello_consume(struct hello_parser *p, buffer *in); /* stops after DONE or ERROR; the rest stays in `in` */
bool             hello_is_done(enum hello_state st);                /* DONE or ERROR */
uint8_t          hello_select(const struct hello_parser *p, bool noauth_enabled);
bool             hello_marshal(buffer *out, uint8_t method);        /* false, unchanged, without 2 free bytes */
```

`VER ≠ 0x05` → `HELLO_ERROR`. `NMETHODS = 0` → `HELLO_DONE` with no offers, so `hello_select` returns `0xFF` (criterion 3). `hello_select` is `0x02` if offered, else `0x00` if offered and `noauth_enabled`, else `0xFF`; the order of the offer never matters (criterion 1).

### `socks5/auth.h`

```c
#define AUTH_FIELD_MAX   255
#define AUTH_STATUS_OK   0x00
#define AUTH_STATUS_FAIL 0x01

enum auth_state { AUTH_VERSION, AUTH_ULEN, AUTH_UNAME, AUTH_PLEN, AUTH_PASSWD, AUTH_DONE, AUTH_ERROR };

struct auth_parser {
    enum auth_state state;
    uint8_t ulen, plen, filled;
    uint8_t uname[AUTH_FIELD_MAX];
    uint8_t passwd[AUTH_FIELD_MAX];
};

void            auth_parser_init(struct auth_parser *p);
enum auth_state auth_parser_feed(struct auth_parser *p, uint8_t b);
enum auth_state auth_consume(struct auth_parser *p, buffer *in);
bool            auth_is_done(enum auth_state st);
void            auth_parser_wipe(struct auth_parser *p);      /* secret_wipe (0004) over passwd and plen */
bool            auth_marshal(buffer *out, uint8_t status);    /* writes 01 <status> */
```

`VER ≠ 0x01` → `AUTH_ERROR`. `ULEN = 0` jumps to `AUTH_PLEN`; `PLEN = 0` ends in `AUTH_DONE`. Empty fields are therefore well framed and fail at the store (criterion 7). The fields live in the parser, not in the I/O buffer, so a 513-byte message passes through a 512-byte buffer (edge case "513-byte sub-negotiation"). `auth_consume` erases each consumed password byte in the I/O buffer. `auth_parser_wipe` erases the parser copy and terminates an incomplete frame.

### `socks5/request.h`

```c
#include <sys/socket.h>

enum socks5_reply {
    SOCKS5_REPLY_SUCCEEDED = 0x00, SOCKS5_REPLY_GENERAL_FAILURE = 0x01, SOCKS5_REPLY_NOT_ALLOWED = 0x02,
    SOCKS5_REPLY_NETWORK_UNREACHABLE = 0x03, SOCKS5_REPLY_HOST_UNREACHABLE = 0x04,
    SOCKS5_REPLY_CONNECTION_REFUSED = 0x05, SOCKS5_REPLY_TTL_EXPIRED = 0x06,
    SOCKS5_REPLY_COMMAND_NOT_SUPPORTED = 0x07, SOCKS5_REPLY_ATYP_NOT_SUPPORTED = 0x08,
};
enum request_cmd  { REQUEST_CMD_CONNECT = 0x01, REQUEST_CMD_BIND = 0x02, REQUEST_CMD_UDP_ASSOCIATE = 0x03 };
enum request_atyp { REQUEST_ATYP_IPV4 = 0x01, REQUEST_ATYP_DOMAIN = 0x03, REQUEST_ATYP_IPV6 = 0x04 };

enum request_state {
    REQUEST_VERSION, REQUEST_CMD, REQUEST_RSV, REQUEST_ATYP, REQUEST_DOMAIN_LEN,
    REQUEST_ADDR, REQUEST_PORT, REQUEST_DONE,
    REQUEST_ERROR_VERSION, REQUEST_ERROR_RSV, REQUEST_ERROR_ATYP,
};

struct request_dest {
    uint8_t  atyp;
    uint8_t  len;              /* 4, 16, or the name length 0..255 */
    uint8_t  addr[255];        /* raw bytes as received, no NUL */
    uint16_t port;             /* host order */
};

struct request_parser {
    enum request_state state;
    uint8_t cmd;
    uint8_t filled;
    struct request_dest dest;
};

void               request_parser_init(struct request_parser *p);
enum request_state request_parser_feed(struct request_parser *p, uint8_t b);
enum request_state request_consume(struct request_parser *p, buffer *in);
bool               request_is_done(enum request_state st);          /* DONE or ERROR_* */
enum socks5_reply  request_error_reply(enum request_state st);      /* ERROR_ATYP → 0x08; any other non-DONE state → 0x01 */
bool               request_marshal_reply(buffer *out, enum socks5_reply rep, const struct sockaddr *bnd);
```

Framing errors stop the parser at the offending byte (`VER`, `RSV`, ATYP). An unknown `CMD` does not: the parser reads the whole request so the reply is sent after the message, and the session answers `0x07` (criteria 15–17). `request_error_reply` on a state that is not done is the "EOF before complete" answer.

`request_marshal_reply` writes 10 bytes `05 rep 00 01 0.0.0.0:0` when `bnd` is NULL (criterion 31); otherwise ATYP `01` for `AF_INET` and for `AF_INET6` IPv4-mapped addresses, and ATYP `04` with 22 bytes for other `AF_INET6` (criterion 32). It returns false, unchanged, when the buffer lacks room; the write buffer is empty whenever a reply is queued, and the smallest `io-buffer-size` is 512, so the session treats false as a programming error routed to `error_state`.

### `socks5/dest.h`

```c
enum dest_verdict { DEST_OK, DEST_INVALID, DEST_DENIED };

struct dest_target {
    bool is_name;
    char name[256];                  /* NUL-terminated copy when is_name; bytes are 0x21..0x7E */
    uint16_t port;
    struct sockaddr_storage addr;    /* when !is_name: AF_INET, or AF_INET6 that is not IPv4-mapped */
    socklen_t addr_len;
};

#define DEST_LISTENERS_MAX 3         /* two SOCKS listeners and one management listener */
struct dest_listener  { struct sockaddr_storage addr; socklen_t len; bool wildcard; };
struct dest_listeners { struct dest_listener items[DEST_LISTENERS_MAX]; size_t n; };

enum dest_verdict dest_from_request(const struct request_dest *in, struct dest_target *out);
void              dest_normalize(struct sockaddr_storage *a, socklen_t *len);   /* ::ffff:a.b.c.d → AF_INET */
enum dest_verdict dest_check_address(const struct sockaddr *a, const struct dest_listeners *l,
                                     bool allow_loopback);
bool              dest_is_self(const struct sockaddr *local, const struct sockaddr *peer,
                               const struct dest_listeners *l);
```

`dest_from_request` (criteria 12, 14, 18): port 0 → `DEST_INVALID`; ATYP `03` with length 0, the name `.`, or any byte ≤ `0x20`, `0x7F` or ≥ `0x80` → `DEST_INVALID`; a name that `netutil_parse_ip` accepts becomes an address target (so scoped literals such as `fe80::1%en0` stay names and fail at the resolver); addresses are normalised; `0.0.0.0` and `::` after normalisation → `DEST_INVALID`. It never returns `DEST_DENIED`: policy is applied per attempt.

`dest_check_address` (criteria 20, 23): unspecified → `DEST_INVALID` regardless of `allow_loopback`; with `allow_loopback` false, `127.0.0.0/8`, `::1`, `::ffff:127.0.0.0/104`, or an exact address-and-port match with a non-wildcard listener → `DEST_DENIED`.

`dest_is_self` (criterion 22): true when `local` and `peer` have the same address and the peer port equals the port of any listener. A wildcard listener cannot be matched before connecting without enumerating interfaces (not POSIX), so the check runs on the connected socket: a TCP connection to one of this host's own addresses has the same local and peer address.

### `socks5/connector.h`

```c
#include <netdb.h>
#include "core/selector.h"
#include "socks5/dest.h"
#include "socks5/request.h"

struct connector_tally {
    unsigned attempts;       /* connect() calls, excluding confirmed self-connections */
    unsigned denied;         /* candidates excluded by policy, including self-connections */
    unsigned invalid;        /* unspecified candidates */
    bool     any_refused;
    int      last_error;     /* errno of the last failed attempt; ETIMEDOUT for our deadline */
};

enum socks5_reply connector_reply_from_errno(int err);
enum socks5_reply connector_failure_reply(const struct connector_tally *t);

struct connector_env {
    fd_selector selector;
    const fd_handler *handler;          /* the session handler, shared with the client descriptor */
    void *data;                         /* the session */
    const struct dest_listeners *listeners;
    const struct settings *settings;
    struct metrics *metrics;
};

enum connector_status { CONNECTOR_PENDING, CONNECTOR_CONNECTED, CONNECTOR_FAILED };

struct connector {
    struct connector_env env;
    struct addrinfo *list;              /* owned; NULL for a single address */
    const struct addrinfo *next;
    struct sockaddr_storage single; socklen_t single_len; bool single_pending;
    int fd;                             /* attempt socket, -1 when none */
    bool registered;
    bool attempt_started;
    enum connector_status status;
    struct sockaddr_storage peer; socklen_t peer_len;   /* address of the current or connected attempt */
    struct connector_tally tally;
};

void connector_init_address(struct connector *c, const struct connector_env *env,
                            const struct sockaddr *a, socklen_t len);
void connector_init_list(struct connector *c, const struct connector_env *env,
                         struct addrinfo *list);                     /* takes ownership */
enum connector_status connector_start(struct connector *c);         /* tries candidates until one is pending or connected */
enum connector_status connector_on_writable(struct connector *c);   /* reads SO_ERROR */
enum connector_status connector_on_timeout(struct connector *c);
int  connector_take_fd(struct connector *c);                        /* after CONNECTED; the fd stays registered */
void connector_release(struct connector *c);                        /* idempotent: drops the attempt, frees the list */
```

`connector_start` loops over the remaining candidates: normalise, `dest_check_address` with `allow-loopback` read now; `DENIED`/`INVALID` increment the tally and continue. Otherwise it creates a socket of that family (`selector_fd_set_nio`, `FD_CLOEXEC`, `netutil_set_nosigpipe`), and calls `connect`:

| `connect` result | Action |
|---|---|
| 0 | `dest_is_self` → close, `denied++`, next; otherwise register `OP_NOOP`, return `CONNECTED` |
| `EINPROGRESS` (or `EINTR`, which POSIX defines as continuing in the background) | register with `OP_WRITE` and `selector_set_timeout(connect-timeout × 1000)`, return `PENDING` |
| any other errno | record it (`ECONNREFUSED` sets `any_refused`), close, next |

`connector_on_writable` reads `SO_ERROR`: 0 → self check, then `CONNECTED` with interest dropped to `OP_NOOP`; non-zero → record, unregister, `connector_start`. `connector_on_timeout` records `ETIMEDOUT`, unregisters and continues. When the candidates run out it returns `FAILED`. `socket()` failing with `EAFNOSUPPORT` moves on to the next candidate; any other `socket()` error ends the request with `FAILED` and `last_error` set, which maps to `0x01`.

`connector_failure_reply` returns `0x05` if any connection was refused. If all candidates were filtered or turned out to be self-connections, it returns `0x02` if any candidate was denied and `0x01` otherwise (criteria 21–22). Other failures map from the last error (criteria 28–29).

The connector records an attempt when it closes or completes, excluding confirmed self-connections (criteria 21–22). It records a fallback when the second counted attempt finishes. A skipped unsupported family preserves the last attempted failure. The connector closes unregistered sockets and updates their descriptor gauge. After registration, the session close handler owns both operations. The session must retain itself while calling connector functions that can unregister an attempt. `connector_take_fd` transfers a connected registration without closing it.

### `socks5/relay.h`

```c
#include "common/buffer.h"
#include "core/selector.h"
#include "dissect/dissect.h"

struct relay_side {
    int fd;
    buffer *in;            /* bytes read from this side, waiting for the other side */
    bool read_closed;      /* EOF read from this side */
    bool write_closed;     /* shutdown(SHUT_WR) sent to this side */
};

struct relay {
    struct relay_side client, dest;
    const struct dissector *dissector;
    void *dissector_state;
    struct credential_sink *sink;
    uint64_t bytes_up, bytes_down;     /* written to the destination / to the client */
};

enum relay_status { RELAY_OK, RELAY_DONE, RELAY_ERROR };

void relay_init(struct relay *r, int client_fd, int dest_fd, buffer *c2d, buffer *d2c,
                const struct dissector *d, void *dstate, struct credential_sink *sink);
enum relay_status relay_on_readable(struct relay *r, int fd, size_t *moved);
enum relay_status relay_on_writable(struct relay *r, int fd, size_t *moved);
void relay_interest(const struct relay *r, fd_interest *client, fd_interest *dest);
```

- **Read** (one `recv` per call into `in`'s write pointer): `n > 0` → `feed(state, dir, ptr, n, sink)` if a dissector is set, then `buffer_write_adv`. `n == 0` → `read_closed`; if `in` is already empty, `shutdown(other, SHUT_WR)` now. `EAGAIN`, `EWOULDBLOCK`, `EINTR` → `RELAY_OK` with `moved = 0`. Other errors → `RELAY_ERROR`.
- **Write** (one `send` with `NETUTIL_SEND_FLAGS` from the other side's `in`): advance by what was sent and `buffer_compact`, so free space is always contiguous at the end and `buffer_can_write` is exact; when `in` empties and its source has `read_closed`, `shutdown(SHUT_WR)`. `ENOTCONN` from `shutdown` counts as closed. `EPIPE`, `ECONNRESET` and other errors → `RELAY_ERROR`.
- **Interest**: a side gets `OP_READ` while it is not `read_closed` and its `in` has room, and `OP_WRITE` while the other side's `in` has bytes (criteria 38, 39).
- **Done** when both sides are `read_closed` and `write_closed` (criterion 40).
- **Dissector.** The session picks it on entering `RELAY`: `dissect_find(peer)` only when `dissectors` is on, then `init()`. D1 passes `sink = NULL`, which is never used because the registry is empty; D2 passes 0004's credential sink (criterion 43).

### `dissect/dissect.h`

```c
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>
#include "access/credlog.h"

enum relay_dir { RELAY_CLIENT_TO_DEST, RELAY_DEST_TO_CLIENT };

struct dissector {
    const char *name;
    bool  (*matches)(const struct sockaddr *dest);
    void *(*init)(void);
    void  (*feed)(void *state, enum relay_dir dir, const uint8_t *bytes, size_t len,
                  struct credential_sink *sink);
    void  (*destroy)(void *state);
};

const struct dissector *dissect_find(const struct sockaddr *dest);   /* first match, or NULL */
```

`dissect.c` holds `static const struct dissector *const registry[] = { NULL };` and scans it to the NULL sentinel (a zero-length array is not C11). D1 always returns NULL; `relay_test` injects a fake dissector through `relay_init`.

### `socks5/server.h` and `socks5/session.h`

```c
/* server.h */
struct socks5_server_deps {
    fd_selector selector;
    struct resolver *resolver;
    struct access *access;
    const struct dest_listeners *listeners;
};
struct socks5_server;

struct socks5_server *socks5_server_new(const struct socks5_server_deps *deps);  /* NULL on ENOMEM */
int    socks5_server_listen(struct socks5_server *srv, int fd);   /* registers a listening fd; srv owns it */
void   socks5_server_close(struct socks5_server *srv);           /* stop accepting, end every session (FR-012) */
void   socks5_server_free(struct socks5_server *srv);            /* unregisters the listeners */
size_t socks5_server_sessions(const struct socks5_server *srv);
void   socks5_server_session_ended(struct socks5_server *srv, struct socks5_session *s);   /* session.c only */

/* session.h, used by server.c only */
struct socks5_session *socks5_session_new(struct socks5_server *srv, const struct socks5_server_deps *deps,
                                          int client_fd, const struct sockaddr *client, socklen_t len);
void socks5_session_end(struct socks5_session *s);              /* to DONE now, no reply (revoke, shutdown) */
```

`socks5_session_new` reads `io-buffer-size` and `handshake-timeout`, allocates the session and its two buffers in one block, registers `client_fd` with `OP_READ`, and returns NULL on failure with the descriptor still owned by the caller.

### `server/options.h` and `server/listen.h`

```c
/* options.h */
struct server_options {
    const char *socks_addr;              /* NULL: 0.0.0.0 and :: */
    uint16_t    socks_port;              /* 1080 */
    const char *mgmt_addr;               /* "127.0.0.1" */
    uint16_t    mgmt_port;               /* 8080 */
    struct seed_config seed;             /* 0004; users point into the caller's array */
};
enum options_result { OPTIONS_RUN, OPTIONS_HELP, OPTIONS_VERSION, OPTIONS_USAGE };

enum options_result options_parse(int argc, char *argv[], struct server_options *out,
                                  struct seed_user *seeds, size_t seeds_cap,
                                  char *err, size_t err_len);
void options_print_help(FILE *out);
void options_print_version(FILE *out);                /* "socks5d " PROJECT_VERSION */

/* listen.h */
struct listen_addr { struct sockaddr_storage addr; socklen_t len; bool v6only; bool is_default_v6; };

size_t listen_socks_addrs(const char *addr, uint16_t port, struct listen_addr out[2]);  /* 0 on a bad address */
int    listen_open(const struct listen_addr *a, int *fd_out);   /* 0 or errno */
bool   listen_failure_fatal(const struct listen_addr *a, int err);
rlim_t listen_nofile_target(rlim_t need, rlim_t soft, rlim_t hard);
int    listen_raise_nofile(rlim_t need, struct rlimit *after);  /* 0 when the soft limit covers need */
```

`options_parse` uses `getopt` with `"a:hl:L:Np:P:u:v"`; `-u` and `-a` append `struct seed_user` entries with roles `user` and `admin` (0004 baseline); `-N` clears `seed.dissectors_enabled`; addresses must pass `netutil_parse_ip`; ports go through `cli_parse_port`. It never exits and never prints; `main` prints `err` (criterion 62). `seeds_cap` is `argc`, so the array is bounded by the command line.

`listen_open`: `socket`, `FD_CLOEXEC`, `selector_fd_set_nio`, `SO_REUSEADDR`, `IPV6_V6ONLY` per `v6only`, `bind`, `listen(SOMAXCONN)`; on failure it closes the socket and returns `errno`. `listen_failure_fatal` is false only for `is_default_v6` with `EAFNOSUPPORT` or `EADDRNOTAVAIL` (criterion 54). `listen_nofile_target` returns `max(soft, min(need, hard))`; `listen_raise_nofile` applies it with `setrlimit` and reports what it got (criterion 56). On macOS `setrlimit` can reject values above `kern.maxfilesperproc` with `EINVAL`; that is reported by the same warning.

## Data and state

### Session

```c
enum session_state {
    HELLO_READ, HELLO_WRITE, AUTH_READ, AUTH_WRITE, REQUEST_READ,
    RESOLVING, CONNECTING, REPLY_WRITE, RELAY, FAIL_WRITE, LINGER, DONE,
    SESSION_STATE_COUNT,
};

struct socks5_session {
    struct state_machine stm;               /* initial HELLO_READ, error_state DONE */
    struct socks5_server *srv;
    struct socks5_server_deps deps;
    struct socks5_session *prev, *next;     /* server's live list */
    int client_fd, dest_fd;                 /* -1 when absent */
    selector_id client_id;                  /* resolver owner */
    unsigned references;                    /* live registrations */
    bool ending;                            /* socks5_session_end already ran */
    bool client_eof;                        /* EOF read before RELAY */
    struct sockaddr_storage client_addr; socklen_t client_len;
    time_t   started;                       /* CLOCK_REALTIME, for the record */
    int64_t  started_ms, handshake_end_ms, fail_end_ms, last_activity_ms;   /* CLOCK_MONOTONIC */
    buffer   rb, wb;                        /* client→proxy then c2d; proxy→client then d2c */
    union { struct hello_parser hello; struct auth_parser auth; struct request_parser request; } p;
    uint8_t  method;
    struct request_dest requested;          /* kept for the access record */
    bool     reached_request;
    struct dest_target target;
    resolver_job_id job; bool job_pending;
    struct connector connector;
    struct relay relay;
    struct access_session link;             /* 0004 user index; kind SOCKS, revoke = session_revoke */
    uint8_t  username[USERS_NAME_MAX]; uint8_t username_len; bool authenticated;
    int      reply;                         /* -1 until a reply is queued in full */
    uint8_t  storage[];                     /* 2 × io-buffer-size */
};
```

One allocation per session (the course pattern), sized `sizeof(struct socks5_session) + 2 × io-buffer-size`: about 9.4 KiB at the default 4 KiB buffers, 9.4 MiB for 1000 sessions (NFR-003, NFR-024). Both descriptors use the same `fd_handler`, whose callbacks forward to `stm_handler_*`; state handlers tell the sides apart by `key->fd`.

### States

| State | Arrival sets | Deadline (registration) | Leaves on |
|---|---|---|---|
| `HELLO_READ` | client `OP_READ` | `handshake_end_ms - now` (client) | complete → `HELLO_WRITE` (`02`/`00`) or `FAIL_WRITE` (`FF`); EOF with no byte → `DONE`; EOF mid-message → `FAIL_WRITE` (`FF`) |
| `HELLO_WRITE` | client `OP_WRITE` | same | flushed → process buffered bytes as `AUTH_READ` (`02`) or `REQUEST_READ` (`00`) |
| `AUTH_READ` | client `OP_READ` | same | done → `AUTH_WRITE` (`01 00`) or `FAIL_WRITE` (`01 01`); `AUTH_ERROR` or EOF → `DONE` |
| `AUTH_WRITE` | client `OP_WRITE` | same | flushed → process buffered bytes as `REQUEST_READ` |
| `REQUEST_READ` | client `OP_READ`; `reached_request = true` | same | see below |
| `RESOLVING` | client `OP_NOOP` | `resolve-timeout` (client) | completion (`handle_block`) → `CONNECTING`, `REPLY_WRITE` or `FAIL_WRITE`; deadline → cancel, `0x04` |
| `CONNECTING` | client `OP_NOOP`, client deadline cleared | `connect-timeout` per attempt (attempt socket) | connector `CONNECTED` → `REPLY_WRITE`; `FAILED` → `FAIL_WRITE` |
| `REPLY_WRITE` | client `OP_WRITE` | `handshake-timeout` from now (client) | flushed → `RELAY` |
| `RELAY` | `relay_interest` on both | `idle-timeout` (client), re-armed lazily | `RELAY_DONE`/`RELAY_ERROR` → `DONE`; idle → `DONE` |
| `FAIL_WRITE` | client `OP_WRITE`; `rb` reset (drops early data); connector released | `fail_end_ms - now` (client) | flushed → `shutdown(SHUT_WR)` → `LINGER`, or `DONE` if `client_eof`; write error → `DONE` |
| `LINGER` | client `OP_READ` | same | EOF or error → `DONE` |
| `DONE` | — | — | `socks5_session_end` |

`REQUEST_READ` complete: an `ERROR_*` or truncated state → `request_error_reply`; `CMD ≠ 0x01` → `0x07`; `dest_from_request` `DEST_INVALID` → `0x01`; a name → `resolver_submit` (`RESOLVER_FULL` → `0x01`) → `RESOLVING`; an address → `connector_init_address` + `connector_start`. Every failure marshals its reply into `wb`, sets `reply`, and returns `FAIL_WRITE`. `fail_end_ms` is set to now + 10 000 the moment the failure is detected (criterion 34).

**Pipelining (criterion 36).** Each write state, once `wb` is empty, calls the next phase's `process` function directly instead of returning a read state. `process` initialises the parser, feeds it what is already in `rb`, and returns the write or failure state if a message is complete, or the read state otherwise. Read states call the same `process` after each `recv`, and compact `rb` first so the parser always has room.

**Early data (criterion 35).** `rb` becomes the relay's `c2d` buffer and `wb` its `d2c` buffer. Bytes left in `rb` after the request are therefore the first bytes written to the destination; on failure `FAIL_WRITE` resets `rb`.

**Idle deadline (criterion 42).** `RELAY` arms the client registration with `idle-timeout`. Every relayed transfer updates `last_activity_ms` without touching the selector. On timeout the session re-reads `idle-timeout`; if `now - last_activity_ms` is below it, it re-arms for the remainder and stays.

**Settings** are read where criterion 45 says. `max-clients` is read by `server.c` at each accept.

### Teardown and ownership

- `references` counts registrations: client, attempt or destination. Each `handle_close` closes its descriptor, calls `metrics_fd_closed`, clears the matching field (`client_fd`, `dest_fd` or `connector.fd`) and decrements `references`; at zero it frees the session.
- `socks5_session_end` runs once (`ending`): append the access record if `reached_request`; `users_detach`; `resolver_cancel` if `job_pending`; `connector_release`; destroy the dissector state; `metrics_session_closed`; `socks5_server_session_ended` (unlinks it and resumes paused accepts); then unregister the destination and the client. The stm's `DONE` arrival, `link.revoke`, and `socks5_server_close` all call it.
- Free runs `stm_handler_close` (idempotent in 0002), then `free`. The resolved `addrinfo` belongs to the connector from `resolver_take` until `connector_release`; nothing else holds it.
- The access record borrows `username`, `client_addr`, `requested.addr` and `connector.peer` from the session for the duration of `accesslog_append`, which formats it at once (0004).

### Accounting call sites

| Event | Calls |
|---|---|
| Accept accepted / rejected by max-clients | `metrics_session_opened`, `metrics_fd_opened` / `metrics_rejected_max_clients` |
| Authentication | `metrics_auth(ok)`; on success `users_attach`; on failure an `ACCESS_OUTCOME_AUTH_FAIL` record with the received username, `started = now`, duration 0 (FR-042) |
| Reply queued in full | `metrics_reply(code)`, `reply = code` |
| Attempt socket created / closed | `metrics_fd_opened` / `metrics_fd_closed`; `metrics_connect_attempt` at completion or close for an attempt that was not excluded as a self-connection, and `metrics_connect_fallback` on the second counted attempt |
| Resolution completed or timed out | `metrics_resolve(ok, latency_ms)` |
| Relayed write of `n` bytes | `metrics_bytes(up, down)`, `users_add_bytes(&link, up, down)` |
| Session end | access record (`ACCESS_OUTCOME_REPLY` with `reply`, or `ACCESS_OUTCOME_NO_REPLY`), `metrics_session_closed` |

### Server and process

`struct socks5_server` holds the deps, up to two listener fds, a `paused` flag, the doubly linked live-session list and its count. The listener handler accepts at most 64 connections per readiness event (criterion 58). Each accepted descriptor gets `selector_fd_set_nio`, `FD_CLOEXEC` and `netutil_set_nosigpipe`; then max-clients is checked against the live count (criterion 55). `EMFILE`, `ENFILE`, `ENOBUFS` or `ENOMEM` set every listener to `OP_NOOP` with a 1 s deadline and log one `warn`; the listener's `handle_timeout`, or the next `socks5_server_session_ended` while paused, restores `OP_READ` (criterion 57).

`main.c` startup, in order: `log_init`; `options_parse` (help or version → stdout, exit 0; usage → stderr, exit 1); `SIGPIPE` ignored; `access_init`; `seed_apply` (errors name the user or position, never the password); `listen_raise_nofile(2 × max-clients + 64)`; `selector_new`; `logsink_attach(selector, STDERR_FILENO)`; `resolver_new`; SOCKS listeners through `listen.c`, recorded in `dest_listeners`; `settings_set_socks_nonloopback`; `socks5_server_new` and `socks5_server_listen`; the management listener through `listen_open` on the `-L`/`-P` address (one `warn` when it is not loopback, criterion 61), its address added to `dest_listeners`, handed to `mgmt_server_new` with the `struct access` members as `mgmt_deps`; `accesslog_attach(log, selector, STDOUT_FILENO)`; `SIGINT`/`SIGTERM` handlers. The handlers use the only two file-scope variables in the server: `static volatile sig_atomic_t signals` and `static fd_selector signal_selector`, set before the handlers are installed (criterion 60).

Loop: `while (signals == 0) selector_select(...)`. `SELECTOR_IO` logs an error and runs the shutdown with exit status 1.

Shutdown (criterion 59): `socks5_server_close`, `mgmt_server_free`; then call `selector_select` while the access or operational log has pending data and `signals < 2`. A silent pipe registered with `OP_NOOP` supplies one shared 2000 ms deadline. Detach stdout, destroy the sessions and resolver, and discard any remaining operational output with `logsink_detach_nowait` before destroying the selector and access aggregate.

## Failure handling

| Path | Result | Cleanup |
|---|---|---|
| `recv`/`send` → `EAGAIN`, `EWOULDBLOCK`, `EINTR`, or a spurious readiness | Stay in the state | None (criterion 46) |
| `connect` → `EAGAIN` or `EWOULDBLOCK` | Retry the same candidate after a short selector deadline within the original connect timeout | Keep the attempt socket (criterion 46) |
| Client EOF in `HELLO_READ` before any byte | `DONE`, no record | Client fd |
| Client EOF mid-hello / mid-request | `05 FF` / `0x01`, `FAIL_WRITE` with `client_eof` | Reply flushed, `SHUT_WR`, close |
| Client EOF or `AUTH_ERROR` in `AUTH_READ` | `DONE`, no answer | Client fd; password wiped |
| Client read or write error before `RELAY` | `DONE` | Job cancelled, attempt closed, record if `reached_request` |
| Handshake deadline | `DONE`, outcome "no reply" if `reached_request` | Same |
| `reply` marshal does not fit | `error_state` (`DONE`), error logged | Same; unreachable with `io-buffer-size ≥ 512` |
| `resolver_submit` → `RESOLVER_FULL` / other error | `0x01` | No job held |
| Resolution failure, no address, or deadline | `0x04` | `resolver_cancel` on the deadline; `addrinfo` freed by the resolver or `connector_release` |
| `handle_block` with `RESOLVER_STALE` from `resolver_take` | Logged, treated as a resolution failure | None held |
| `socket()` fails during an attempt | `EAFNOSUPPORT` → next candidate; other → `0x01` | Nothing registered |
| `connect` immediate error / `SO_ERROR` / attempt deadline | Next candidate, or the tally's reply | Attempt fd unregistered and closed |
| `selector_register` of an attempt fails | Recorded as a failed attempt with `ENOMEM` (maps to `0x01`); next candidate | Socket closed |
| Self-connection after connect | Candidate denied | Attempt fd closed |
| `getsockname` fails on success | Success reply with `0.0.0.0:0` | None |
| Write error in `FAIL_WRITE`, or deadline in `FAIL_WRITE`/`LINGER` | `DONE` | Client fd |
| `RELAY_ERROR`, `RELAY_DONE`, idle | `DONE` | Both fds, dissector state |
| `init` of a matched dissector returns NULL | Relay without dissector, one `warn` | None |
| Revocation (`USER DEL`) or `socks5_server_close` | `socks5_session_end` in any state | Everything above; record with "no reply" when no reply was queued |
| `accept` → `ECONNABORTED`, `EINTR`, `EAGAIN` | Next accept or return | None |
| `accept` → `EMFILE`, `ENFILE`, `ENOBUFS`, `ENOMEM` | Pause 1 s or until a session ends | None |
| `socks5_session_new` fails | `warn`, descriptor closed | No session |
| Max-clients reached | Accepted fd closed at once | `metrics_rejected_max_clients` |
| Listener open fails | Default IPv6 unavailable: `warn`, continue; otherwise stderr and exit 1 | Everything opened so far released |
| Management listener open, `mgmt_server_new` or `seed_apply` fails | stderr, exit 1 | Same; the listener fd is closed by `main` when `mgmt_server_new` returns NULL |
| `setrlimit` refused or hard limit too low | `warn` with need, soft and hard | None |
| `selector_select` → `SELECTOR_IO` | Error logged, shutdown, exit 1 | Shutdown sequence |
| Second signal during the drain | Drain skipped | Shutdown continues, exit 0 |

No path calls `abort` or `exit` outside `main`, and no network input can reach an `assert`.

## Decisions

- ADR-0002 (rewritten, attributed derivatives), ADR-0003 (poll selector, deadlines), ADR-0004 (resolver pool, cancellation), ADR-0005 (CONNECT only), ADR-0007 and ADR-0008 (store, auth by default), ADR-0010 (records through the ring), ADR-0011 (`SIGPIPE` via `netutil`), ADR-0017 (layers), ADR-0018 (sequential attempts), ADR-0019 (loopback deny), ADR-0021 (state machine), ADR-0022 (read tap).
- **Hand-written parsers, not the table-driven engine.** The three messages are length-prefixed; a counter-driven `switch` per byte is shorter and easier to test than class tables. The 0002 engine stays for keyword matching (D2 POP3, management). Both keep the byte-at-a-time property NFR-003 needs.
- **Readings of the ADRs**, none of which reverses a decision, so no new ADR:
  - `REPLY_WRITE` gets a fresh `handshake-timeout` window. ADR-0021's table says "10 s from accept", but ADR-0018 already lets the connect phase run past it; without a fresh window every slow name would close without a reply. T6's PR amends that row of ADR-0021.
  - The handshake deadline closes without a reply. RFC 1928 defines no reply before a complete request, and a `0x01` sent to a client that stopped mid-message would only add a write to a peer that is not reading.
  - Policy-excluded candidates are filtered before attempting and do not count as attempts; only when none remains is `0x02` (or `0x01` for unspecified ones) the answer. ADR-0018's "`0x05` if any refused, else the last failure" then applies to real attempts only.
  - Wildcard listeners are matched after connecting, with `dest_is_self`. The connection briefly reaches our own listener, which sees an immediate EOF; nothing is sent on it.
  - IPv4-mapped destinations are connected as IPv4, so behaviour does not depend on the host's `IPV6_V6ONLY` default.
  - `RESOLVING` and `CONNECTING` keep `OP_NOOP` on the client as ADR-0021 says. With 0002's selector an `OP_NOOP` registration receives no `POLLHUP`, so a client that vanishes in those states is noticed when the reply is written, and its session holds its slot until then, bounded by the resolve and connect deadlines. Detecting it earlier would mean read interest in those states and an ADR-0021 change; it is listed as a limitation for the report.
  - Default SOCKS listeners are `0.0.0.0` and `::` with `IPV6_V6ONLY`, so IPv6 clients are served without changing the course defaults for IPv4. The management default stays one `127.0.0.1` listener (0005).
  - The shutdown drain is capped at 2 s, as 0004 expects, inside RFC 1928's 10 s for pending failure replies (those are dropped at shutdown; FR-012 closes every session).
- **`EMFILE` resume.** A paused accept resumes when one of our sessions ends or after 1 s, whichever comes first; the timer covers descriptors freed elsewhere (management sessions, the resolver), and 0005 applies the same rule to its listener.

## Test plan

Unit tests (`check`, `tests/server/`), all run by `make test`, `make asan` and the valgrind job; the session tests also run under `make tsan` because they use the real resolver pool (NFR-016, NFR-018).

- `socks5/hello_test`, `auth_test`, `request_test`: every valid message fed whole, byte by byte, and in 1000 seeded random splits, with trailing bytes left in the buffer; every byte value at every position (`all_bytes`); `NMETHODS = 0`; the method selection matrix (offers × `no-auth`); `VER`/`RSV`/ATYP errors stop at the right byte; unknown `CMD` parses fully; empty user and password; 255-byte fields; `auth_parser_wipe` leaves no password byte; 100 000 seeded random inputs never read past the message (ASan); reply marshalling for no `bnd`, IPv4, IPv6, IPv4-mapped, and a full buffer.
- `socks5/dest_test`: every rule of `dest_from_request` (all 256 byte values in first, middle and last position of a name, `.`, empty, trailing dot, literals in ATYP `03`, scoped literal, port 0, unspecified in each form); `dest_check_address` over the loopback ranges, their neighbours (`126.255.255.255`, `128.0.0.0`, `::2`, `::ffff:128.0.0.1`), exact listener matches, wildcard listeners, and `allow_loopback` both ways; `dest_is_self` over address pairs.
- `socks5/connector_test` (real loopback sockets, real selector, `allow-loopback` on): `errno_map` table; `connector_failure_reply` table; one attempt for an address; `sequential` over silent (a listener with a full backlog), refused (`refused_port`) and open candidates; `refused_wins`; `filter_then_attempt`; `immediate_failure_moves_on` (an `AF_INET6` candidate where IPv6 is unavailable, or a forced `EAFNOSUPPORT` family); `socket_failure` under a lowered `RLIMIT_NOFILE`; `immediate_connect`; `self_connection` (skipped without a non-loopback IPv4); metrics counts after each.
- `socks5/relay_test` (socketpairs, no state machine, a small poll loop in the test): 1 MiB random payload each way with minimum `SO_SNDBUF`/`SO_RCVBUF`, compared by SHA-256; `backpressure` (the reader stops: no more `recv` on the source once the buffer is full, then resumes); `compaction`; `half_close_c2d`, `half_close_d2c`, `both_eof_drains`; `reset`; `tap_order` with a fake dissector recording every `feed` call; NULL dissector makes no calls.
- `dissect/dissect_test`: `empty_registry` returns NULL for IPv4, IPv6 and port 110.
- `socks5/session_test` (real selector, real 0004 `access` in memory, real resolver with a `lookup` stub that blocks on a test condition variable; client side over a socketpair; destinations on loopback): `pipelined_handshake`, `early_data`, `linger`, `linger_partial_write`, `close_while_resolving`, `close_while_connecting`, `reset_before_reply`, `resolve_timeout`, `resolver_full`, `idle_timeout`, `reply_after_long_connect`, `spurious_wakeup` (handlers invoked directly with nothing ready), `revoke_each_state`; after every case: `socks5_server_sessions` is 0, `metrics` `sessions_current` and `fds_in_use` are back to their start, and one access record exists for each session that reached the request.
- `server/options_test` (check fork mode, so `getopt` starts fresh in each case): defaults; every option; `-p 0`, `-p 65536`, `-p x`, `-l example.org`, `-L 1.2.3`, an unknown option, a missing argument, `-h`, `-v`; `-u` and `-a` order kept; `-N`.
- `server/listen_test`: `listen_socks_addrs` for no address, `0.0.0.0`, `::`, `::1`, invalid; `listen_open` on port 0 gives a non-blocking, close-on-exec socket; `listen_failure_fatal` table; `nofile_target` table (soft above need, need above hard, `RLIM_INFINITY` hard).

Conformance (`tools/conformance/`, 0001 harness, real `bin/socks5d`): `test_negotiation.py`, `test_auth.py`, `test_request.py`, `test_replies.py`, `test_close.py`, `test_early_data.py`, `test_timeouts.py`, `test_relay.py`, `test_limits.py`, `test_shutdown.py`, with the cases named in requirements.md's edge-case tables. Settings come from `proxy_with`/`fresh_proxy`; the access record is read from the proxy's stdout. Every reply code `0x00`–`0x08` that the proxy can send is produced at least once; `0x03` is covered by the unit mapping only, because CI runners cannot reliably produce `ENETUNREACH` (0001 matrix).

End-to-end and load: curl `--socks5-hostname` and `--socks5` (0001/T5); stress smoke with 500 sessions (0001/T6); Test A and Test B with max-clients 1000 and raised (0006); the lab's mock DNS name with dead, refused and live addresses for FR-006, and its reset and slow mocks for criteria 39 and 41 (0006).

Manual, recorded in the T11 PR and in the report's test examples (0007): Firefox with `network.proxy.socks5_remote_dns` on and credentials; Chromium with `--proxy-server=socks5://…` and `no-auth` on, then off (expects the `05 FF` failure); proxychains-ng with `proxy_dns`.
