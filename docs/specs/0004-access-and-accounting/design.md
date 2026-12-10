# Access and accounting: design

## Modules touched

All new, under `src/server/access/` (ADR-0017). Every module is a `.c`/`.h` pair with its prefix; everything else is `static`. `access/` depends downward only: on `core/selector` (the log drain) and on `common/log` and `common/netutil` (0002). `socks5/` and `mgmt/` call it; it never calls them, except through the `revoke` function pointer they register (ADR-0017).

Everything runs on the event-loop thread. Resolver workers never touch `access/`: their completions are handled on the loop (ADR-0004), so no module here needs locks or atomics. `access/` allocates memory only in its `*_new`/`access_init` functions; nothing on the event-loop path calls `malloc`.

| Module | Job | Seam reason |
|---|---|---|
| `sha256` | FIPS 180-4 SHA-256, own code (ADR-0007, C-003) | Pure function, NIST-vector tested in isolation |
| `secret` | Seed from `/dev/urandom`, salt derivation, constant-time compare, wipe | Keeps every byte of secret handling in one reviewed file |
| `users` | User store, roles, validation, invariants, per-user session index and byte counters | Shared by SOCKS auth (0003) and management (0005); invariants enforced in one place |
| `settings` | The S5MP §6 table, parse, validate, render, pull reads | One source for names and ranges; pure parsing |
| `metrics` | The S5MP §5 counters and gauges | One source for names; event functions keep callers out of the fields |
| `accesslog` | Record formatter, ring buffer, selector drain, last-N query | Formatter is pure; the drain is the only I/O in `access/` |
| `seed` | Command-line seeds → store and settings | Isolates option letters from the store (BR-010) |
| `credlog` | Header only: credential record and sink for D2 dissectors | The type ADR-0022's `feed` needs, no D1 code |
| `access` | Aggregate that creates, owns and destroys the above | One object for `main` to build and hand to `socks5/` and `mgmt/` |

### `sha256.h`

```c
#define SHA256_DIGEST_LEN 32
#define SHA256_BLOCK_LEN 64

struct sha256 {
    uint32_t state[8];
    uint64_t total_len;               /* bytes fed so far */
    uint8_t block[SHA256_BLOCK_LEN];
    size_t block_fill;
};

void sha256_init(struct sha256 *ctx);
void sha256_update(struct sha256 *ctx, const void *data, size_t len);
void sha256_final(struct sha256 *ctx, uint8_t out[SHA256_DIGEST_LEN]); /* wipes ctx */
void sha256_digest(const void *data, size_t len, uint8_t out[SHA256_DIGEST_LEN]);
```

### `secret.h`

```c
#define SECRET_SEED_LEN 32
#define SECRET_SALT_LEN 16

struct secret {
    uint8_t seed[SECRET_SEED_LEN];
    uint64_t counter;
};

int  secret_init(struct secret *s);                        /* secret_init_from(s, "/dev/urandom") */
int  secret_init_from(struct secret *s, const char *path); /* 0, or -1 with errno set */
void secret_salt(struct secret *s, uint8_t out[SECRET_SALT_LEN]);
bool secret_equal(const void *a, const void *b, size_t len); /* constant time in len */
void secret_wipe(void *p, size_t len);                     /* not optimised away */
void secret_destroy(struct secret *s);                     /* wipes the seed */
```

- `secret_init_from` opens with `O_RDONLY | O_CLOEXEC`, reads until 32 bytes arrive (retrying on `EINTR`, failing on EOF or any other error), closes. It runs once in `main` before the selector exists, so the blocking read is outside the event loop (C-005 concerns sockets on the loop). Tests use the `_from` form with a missing path and a short regular file.
- `secret_salt` returns the first 16 bytes of `SHA-256(seed ‖ counter as 8 big-endian bytes)` and increments `counter`. Salts must be unique, not secret; a counter under a 256-bit random seed gives that without reading the device again.
- `secret_equal` ORs the XOR of every byte pair into an accumulator read through a `volatile` pointer and tests it once at the end. `secret_wipe` writes zeros through a `volatile unsigned char *`.

### `users.h`

```c
#define USERS_NAME_MAX 255
#define USERS_PASS_MAX 255
#define USERS_CAPACITY_DEFAULT 256
#define USERS_CAPACITY_MAX 1000      /* one S5MP multi-line body (s5mp-v1 §2.1) */

enum user_role { USER_ROLE_USER, USER_ROLE_ADMIN };

enum users_result {
    USERS_OK, USERS_INVALID, USERS_EXISTS, USERS_NOTFOUND, USERS_DENIED, USERS_LIMIT,
};

enum access_session_kind { ACCESS_SESSION_SOCKS, ACCESS_SESSION_MGMT };

/* Embedded in each SOCKS session (0003) and management session (0005). */
struct access_session {
    enum access_session_kind kind;                   /* set by the owner */
    void (*revoke)(struct access_session *self);     /* set by the owner */
    struct users_entry *user;                        /* owned by users; NULL when detached */
    struct access_session *prev, *next;              /* owned by users */
};

struct users_info {                                  /* a copy, safe to keep across loop iterations */
    uint8_t name[USERS_NAME_MAX];
    uint8_t name_len;
    enum user_role role;
    uint32_t open_sessions;                          /* SOCKS sessions only */
    uint64_t bytes_up, bytes_down, sessions_total;
};

struct users *users_new(size_t capacity, struct secret *secret);
void users_free(struct users *u);   /* detaches every session without revoking */

bool users_valid_name(const uint8_t *name, size_t len);
bool users_valid_password(const uint8_t *pass, size_t len);
bool users_parse_role(const char *text, size_t len, enum user_role *out);
const char *users_role_name(enum user_role role);   /* "user" or "admin" */

enum users_result users_add(struct users *u, const uint8_t *name, size_t name_len,
                            const uint8_t *pass, size_t pass_len, enum user_role role);
enum users_result users_delete(struct users *u, const uint8_t *name, size_t name_len,
                               const uint8_t *actor, size_t actor_len,
                               bool keep_socks_sessions, size_t *revoked);
enum users_result users_set_password(struct users *u, const uint8_t *name, size_t name_len,
                                     const uint8_t *pass, size_t pass_len);
enum users_result users_set_role(struct users *u, const uint8_t *name, size_t name_len,
                                 enum user_role role);

/* NULL on any failure. The pointer is valid until control returns to the selector. */
struct users_entry *users_authenticate(struct users *u, const uint8_t *name, size_t name_len,
                                       const uint8_t *pass, size_t pass_len);
enum user_role users_entry_role(const struct users_entry *e);

void users_attach(struct users *u, struct users_entry *e, struct access_session *s);
void users_detach(struct users *u, struct access_session *s);         /* no-op when detached */
void users_add_bytes(struct access_session *s, uint64_t up, uint64_t down);

size_t users_count(const struct users *u);
/* Smallest user strictly after `after` in byte order (after_len 0 = first). false at the end. */
bool users_next(const struct users *u, const uint8_t *after, size_t after_len, struct users_info *out);
```

- `users_next` lets 0005 stream `USERS` and `METRICS USERS` across several writable callbacks with a name cursor and no sort buffer. It costs O(capacity) per call, O(capacity²) per listing: about 65 000 byte comparisons at the default capacity, well under a millisecond.
- The acting admin's name, not a session pointer, is passed to `users_delete`, so the store stays independent of `mgmt/`.
- The session copies the username into its own storage at authentication (0003 already has it from the RFC 1929 message). The access record therefore does not depend on the user still existing.

### `settings.h`

```c
enum setting_id {
    SETTING_NO_AUTH, SETTING_ALLOW_LOOPBACK, SETTING_MAX_CLIENTS, SETTING_IO_BUFFER_SIZE,
    SETTING_HANDSHAKE_TIMEOUT, SETTING_RESOLVE_TIMEOUT, SETTING_CONNECT_TIMEOUT,
    SETTING_IDLE_TIMEOUT, SETTING_MGMT_IDLE_TIMEOUT, SETTING_LOG_LEVEL,
    SETTING_KEEP_SESSIONS_ON_DELETE, SETTING_DISSECTORS,
    SETTING_COUNT,
};

enum settings_result { SETTINGS_OK, SETTINGS_UNKNOWN, SETTINGS_INVALID };

#define SETTINGS_VALUE_MAX 16   /* longest rendered value plus NUL */

struct settings *settings_new(void);              /* every setting at its default */
void settings_free(struct settings *s);

bool settings_lookup(const char *name, size_t len, enum setting_id *out); /* case-insensitive */
const char *settings_name(enum setting_id id);                            /* canonical lower case */
enum settings_result settings_set(struct settings *s, enum setting_id id,
                                  const char *value, size_t len);
size_t settings_render(const struct settings *s, enum setting_id id,
                       char out[SETTINGS_VALUE_MAX]);

bool settings_bool(const struct settings *s, enum setting_id id);     /* bool settings only */
uint32_t settings_uint(const struct settings *s, enum setting_id id); /* int, bytes, seconds, log level */

void settings_set_socks_nonloopback(struct settings *s, bool nonloopback); /* set once by main */
```

The private table in `settings.c` is the single copy of S5MP §6:

| Name | Type | Default | Range | Read by (pull) |
|---|---|---|---|---|
| `no-auth` | bool | off | | method negotiation (0003) |
| `allow-loopback` | bool | off | | each connection attempt (0003) |
| `max-clients` | uint | 1000 | 1–65535 | each accept (0003) |
| `io-buffer-size` | uint | 4096 | 512–65536 | session creation (0003) |
| `handshake-timeout` | uint | 10 | 1–600 | accept (0003) |
| `resolve-timeout` | uint | 5 | 1–60 | entering `RESOLVING` (0003) |
| `connect-timeout` | uint | 5 | 1–60 | each connection attempt (0003) |
| `idle-timeout` | uint | 300 | 1–86400 | each relay deadline reset (0003) |
| `mgmt-idle-timeout` | uint | 300 | 10–86400 | each management deadline reset (0005) |
| `log-level` | enum | info | error, warn, info, debug | pushed to `common/log` on set |
| `keep-sessions-on-delete` | bool | off | | `USER DEL` (0005) |
| `dissectors` | bool | on | | entering `RELAY` (0003, D2) |

`log-level` is the one push: `common/log` sits below `access/`, so it cannot pull, and `settings_set` calls `log_set_level` (0002) directly. The `no-auth` warning (ADR-0008) is emitted when `no-auth` is activated on a non-loopback listener or when startup binds such a listener with `no-auth` already on. It uses the operational log at warning severity even when the configured level is `error`.

### `metrics.h`

```c
#define METRICS_COUNT 28    /* names in s5mp-v1 §5 order, reply_00..reply_08 expanded */

struct metric_value { const char *name; uint64_t value; };

struct metrics *metrics_new(const struct timespec *start);   /* CLOCK_MONOTONIC */
void metrics_free(struct metrics *m);

void metrics_session_opened(struct metrics *m);      /* total++, current++, peak */
void metrics_session_closed(struct metrics *m);      /* current-- (floor 0) */
void metrics_rejected_max_clients(struct metrics *m);
void metrics_bytes(struct metrics *m, uint64_t up, uint64_t down);
void metrics_auth(struct metrics *m, bool success);
void metrics_mgmt_session_opened(struct metrics *m);
void metrics_mgmt_session_closed(struct metrics *m);
void metrics_mgmt_auth_failure(struct metrics *m);
void metrics_reply(struct metrics *m, uint8_t code);  /* 0x00..0x08; others ignored */
void metrics_connect_attempt(struct metrics *m);
void metrics_connect_fallback(struct metrics *m);     /* once per request that needed a second address */
void metrics_resolve(struct metrics *m, bool success, uint64_t latency_ms);
void metrics_fd_opened(struct metrics *m);
void metrics_fd_closed(struct metrics *m);
void metrics_log_dropped(struct metrics *m);          /* called by accesslog */

size_t metrics_snapshot(const struct metrics *m, const struct timespec *now,
                        struct metric_value out[METRICS_COUNT]);
```

Per-user bytes and session totals live in `users` (`users_next`), because they must disappear with the user. `fds_in_use` is a gauge kept by the owners of descriptors calling `metrics_fd_opened`/`closed` (0003, 0005, the listeners in `main`); `access/` itself owns none.

### `accesslog.h`

```c
#define ACCESSLOG_LINE_MAX 1024
#define ACCESSLOG_CAPACITY_DEFAULT 1024   /* records, about 1 MiB */
#define ACCESSLOG_CHUNK 4096              /* bytes per write() call */

enum access_outcome { ACCESS_OUTCOME_REPLY, ACCESS_OUTCOME_NO_REPLY, ACCESS_OUTCOME_AUTH_FAIL };
enum access_dest_kind { ACCESS_DEST_NONE, ACCESS_DEST_IPV4, ACCESS_DEST_IPV6, ACCESS_DEST_DOMAIN };

struct access_dest {
    enum access_dest_kind kind;
    union {
        struct in_addr v4;
        struct in6_addr v6;
        struct { const uint8_t *name; uint8_t len; } domain;   /* bytes as received */
    } addr;
    uint16_t port;                                             /* host order */
};

struct access_record {
    time_t started;                     /* CLOCK_REALTIME at accept */
    uint64_t duration_ms;               /* CLOCK_MONOTONIC delta */
    const uint8_t *username;            /* NULL or len 0 -> "-" */
    size_t username_len;
    const struct sockaddr *client;
    struct access_dest requested;
    const struct sockaddr *connected;   /* NULL -> "-" */
    enum access_outcome outcome;
    uint8_t reply;                      /* when outcome == ACCESS_OUTCOME_REPLY */
    uint64_t bytes_up, bytes_down;
};

size_t accesslog_format(const struct access_record *r, char out[ACCESSLOG_LINE_MAX]);

struct accesslog *accesslog_new(size_t capacity, struct metrics *m);
void accesslog_free(struct accesslog *log);

void accesslog_append(struct accesslog *log, const struct access_record *r);
int  accesslog_attach(struct accesslog *log, fd_selector s, int fd); /* 0 or -1 */
void accesslog_detach(struct accesslog *log);                        /* never closes fd */
bool accesslog_pending(const struct accesslog *log);

uint64_t accesslog_end(const struct accesslog *log);                  /* seq of the next record */
uint64_t accesslog_first(const struct accesslog *log, size_t n);      /* seq of the oldest of the last n held */
bool accesslog_get(const struct accesslog *log, uint64_t seq,
                   const char **line, size_t *len);                   /* false once overwritten */
```

- The formatter writes addresses with the shared `common/netutil` formatter (0002), which must produce `[addr]:port` for IPv6 and never overflow (audit finding 4). For requested IPv4/IPv6 destinations it builds a `sockaddr_in`/`sockaddr_in6` on the stack.
- The timestamp is the session start (`gmtime_r`, POSIX): with the duration it gives the whole interval an administrator needs for a complaint. A failed-authentication record has its own time and a duration of 0.
- Escaping (criterion 30) is one static function used for the username and the domain. Valid usernames and FR-016-valid names never contain an escaped byte, so they are written as they are.
- `fd_selector`, `selector_register`, `selector_set_interest`, `selector_unregister_fd`, `OP_NOOP` and `OP_WRITE` are the course-shaped selector API from 0002 (ADR-0003).

### `seed.h`

```c
struct seed_user {
    char *spec;              /* "name:password", writable (argv storage) */
    enum user_role role;
};

struct seed_config {
    struct seed_user *users;
    size_t user_count;
    bool dissectors_enabled; /* -N clears it (FR-061, used from D2) */
};

enum seed_error_kind { SEED_NO_COLON, SEED_BAD_NAME, SEED_BAD_PASSWORD, SEED_DUPLICATE, SEED_FULL };

struct seed_error {
    enum seed_error_kind kind;
    size_t index;                            /* position in users[] */
    char name[USERS_NAME_MAX + 1];           /* empty unless the name itself is valid */
};

int seed_apply(struct access *a, const struct seed_config *cfg, struct seed_error *err); /* 0 or -1 */
```

The server option parser (0003, on `common/cli`) fills `struct seed_config` and prints `struct seed_error`; only it knows the letters. Baseline until BR-010 is answered: `-u name:pass` adds a `user` (course `args.c`), and `-a name:pass` adds an `admin` (the dedicated option ADR-0007 requires; the course set has none). The course limit of ten `-u` options is replaced by the store capacity. When the arguments document arrives, only the option table in 0003 changes.

### `credlog.h`

```c
struct credential_record {
    time_t when;
    const uint8_t *socks_user;  size_t socks_user_len;   /* the session's authenticated user */
    const struct sockaddr *destination;
    const char *protocol;                                /* "pop3" */
    const uint8_t *username;    size_t username_len;     /* observed in the stream */
    const uint8_t *password;    size_t password_len;
};

struct credential_sink {
    void (*report)(struct credential_sink *self, const struct credential_record *r);
};
```

D1 ships only this header; `dissect/` (0003) includes it for the `feed` signature of ADR-0022. D2 adds `credlog.c`, a bounded ring next to the access log, and `CREDS`.

### `access.h`

```c
struct access_limits {
    size_t users_capacity;  /* USERS_CAPACITY_DEFAULT, at most USERS_CAPACITY_MAX */
    size_t log_capacity;    /* ACCESSLOG_CAPACITY_DEFAULT */
};

struct access {
    struct secret secret;
    struct users *users;
    struct settings *settings;
    struct metrics *metrics;
    struct accesslog *log;
};

int  access_init(struct access *a, const struct access_limits *lim, const struct timespec *start);
void access_destroy(struct access *a);    /* reverse order; wipes the seed */
```

`main` (0003) calls `access_init`, then `seed_apply`, then binds, then `settings_set_socks_nonloopback` and `accesslog_attach(log, selector, STDOUT_FILENO)`.

## Data and state

### User store

A fixed array of `capacity` entries allocated by `users_new`; a slot is free when `in_use` is false. Lookup is a linear scan comparing length then bytes (at most 1000 entries). The store also keeps `count` and `admin_count`, so the invariants are O(1) checks.

```c
struct users_entry {                     /* private to users.c */
    bool in_use;
    uint8_t name_len;
    uint8_t name[USERS_NAME_MAX];
    enum user_role role;
    uint8_t salt[SECRET_SALT_LEN];
    uint8_t digest[SHA256_DIGEST_LEN];   /* SHA-256(salt || password) */
    struct access_session *sessions;     /* head of a doubly linked list */
    uint32_t socks_open, mgmt_open;
    uint64_t bytes_up, bytes_down, sessions_total;
};
```

The store also holds one dummy entry with a random salt and digest, used by `users_authenticate` when the name is unknown (criterion 4).

Operation rules:

- `users_add`: validate name, password and role first; then `EXISTS`, then `LIMIT`; then take a fresh salt, hash, fill the slot. `users_set_password` takes a fresh salt too.
- `users_delete`: `NOTFOUND`; `DENIED` if `name == actor` or the target is the last admin. Then pop sessions from the head one at a time. For each, unlink it and set `s->user = NULL`; then call `s->revoke(s)` unless it is a SOCKS session and `keep_socks_sessions` is true. The store never touches a session after calling its `revoke`, because the owner may free it inside the callback. Finally wipe the slot.
- `users_set_role` to `user` on the last admin: `DENIED`. Demoting an admin pops and revokes only `ACCESS_SESSION_MGMT` sessions in the same way. A management session that demotes itself is revoked inside its own command, so 0005's `revoke` must mark the session to close after its reply is flushed instead of freeing it on the spot.
- `users_attach`: link at the head, increment `socks_open` or `mgmt_open`, and increment `sessions_total` for SOCKS sessions. `users_detach`: when `s->user` is NULL, return; otherwise unlink and decrement.
- `users_add_bytes`: when `s->user` is NULL, return. Global byte metrics are separate calls (`metrics_bytes`), so bytes of kept sessions still count globally.

Plaintext passwords: `users_add` and `users_set_password` hash straight from the caller's buffer; the only copy is the SHA-256 block buffer, which `sha256_final` wipes. Callers (0003 parser buffers, 0005 line buffer, the seeder) wipe their own buffers with `secret_wipe`.

### Settings

An array `uint32_t value[SETTING_COUNT]`; booleans are 0 or 1 and `log-level` is the `common/log` level index. `settings_set` parses into a local variable and assigns only on success.

### Metrics

One private struct of `uint64_t` fields plus the start `timespec`. `metrics_snapshot` fills the 28 values from a `static const char *const names[METRICS_COUNT]` table, which is the only place the names appear. `uptime_seconds` is `now - start` in whole seconds.

### Access log ring

```text
slots[capacity]: { uint16_t len; char line[ACCESSLOG_LINE_MAX]; }
next      sequence number of the next record appended (record seq lives in slots[seq % capacity])
drain     sequence number of the next record to copy into the chunk (drain <= next)
chunk[ACCESSLOG_CHUNK], chunk_len, chunk_off    bytes in flight to the descriptor
state     DETACHED | ATTACHED | FAILED
```

- **Append.** Format into `slots[next % capacity]`. Before that, when attached and `next - drain == capacity`, increment `drain` and call `metrics_log_dropped`. Then `next++`. When attached and write interest is off, set `OP_WRITE`. When detached or failed, set `drain = next`: nothing is pending, and the record is kept only for queries.
- **Drain** (`handle_write`). When `chunk_off == chunk_len`, refill the chunk with whole records from `drain` while they fit (a record is at most 1024 bytes, so at least four fit). Then make one `write(fd, chunk + chunk_off, chunk_len - chunk_off)`. Add the result to `chunk_off`. When the chunk and the ring are both empty, set interest to `OP_NOOP`. The chunk is a copy, so a later append can overwrite the ring slot of a half-written record without tearing the output line.
- **Query.** `accesslog_first(n)` is `next - min(n, next, capacity)`. `accesslog_get(seq)` succeeds while `next - seq <= capacity` and `seq < next`. A record stays queryable after it is drained, until it is overwritten. 0005 streams `LOG` by sequence number; a record overwritten mid-stream makes `accesslog_get` return false, and 0005 skips it.
- **Attach/detach.** `accesslog_attach` saves `fcntl(fd, F_GETFL)`, adds `O_NONBLOCK`, and registers with `OP_NOOP` (or `OP_WRITE` when records are pending). `accesslog_detach` unregisters and restores the saved flags. The flags of stdout live on a file description shared with the parent shell, so restoring them matters when stdout is a terminal.

Shutdown (FR-012) is driven by 0003's `main`: after stopping the sessions it keeps the loop running while the access or operational log has pending output, for at most 2 s total, then calls `accesslog_detach`.

### Lifetimes

`struct access` lives in `main` for the whole run. Entries live in the store; `struct access_session` lives inside its owner's session and is linked into the store only between `users_attach` and `users_detach` or a revoke. Records are formatted on append, so `struct access_record` and the pointers in it only need to live for the duration of `accesslog_append`.

## Failure handling

| Failure | Handling |
|---|---|
| `/dev/urandom` cannot be opened, or read fails or returns EOF before 32 bytes | `secret_init` returns -1; `main` prints the error to stderr and exits with status 1 before binding. The descriptor is closed on every path. |
| `malloc` fails in `users_new`, `settings_new`, `metrics_new` or `accesslog_new` | Returns NULL. `access_init` frees what it already built in reverse order and returns -1, and startup fails. |
| Invalid name, password, role or setting value | `USERS_INVALID` or `SETTINGS_INVALID`; nothing changes. |
| Store full | `USERS_LIMIT`; nothing changes. |
| Invariant violation | `USERS_DENIED`; nothing changes. |
| Unknown user on authentication | Dummy hash and compare, then NULL. The caller cannot distinguish it from a wrong password. |
| A `revoke` callback frees its session | Safe: the store unlinks the session first and never touches it again. |
| A `revoke` callback calls `users_detach` | No-op, because `s->user` is already NULL. |
| `users_free` with sessions still attached | Every session is unlinked and its `user` cleared without calling `revoke`. At shutdown the owners have already closed their sessions. |
| Seed error | `seed_apply` stops at the first bad seed and returns -1 with `seed_error`; `main` prints the kind and position (and the name if valid) and exits with status 1. Users already added are freed with the store. |
| Metrics reply code above `0x08` | Ignored (criterion 25). |
| `sessions_current`, `mgmt_sessions_current` or `fds_in_use` would go below zero | Stays at 0 (criterion 23). |
| Ring full | Oldest undrained record dropped, `log_dropped` incremented. Append never fails and never blocks. |
| `write` returns `EAGAIN`, `EWOULDBLOCK` or `EINTR` | Nothing changes; the write interest stays on, so the selector calls back. |
| `write` returns 0 or a short count | `chunk_off` advances by the count; the rest goes on the next callback. |
| `write` fails with `EPIPE`, `EBADF`, `ENOSPC` or anything else | One `log_error` (operational log, stderr); unregister; state `FAILED`; `drain = next`. `SIGPIPE` is ignored process-wide by `main` (0003), so a closed pipe yields `EPIPE` instead of killing the process. |
| `accesslog_attach`: `fcntl` or `selector_register` fails | Returns -1 with the saved flags restored. `main` logs it and continues with the log in `FAILED` state, so queries still work. |

## Decisions

- ADR-0007: one store with roles, salted SHA-256 of our own, constant-time compare, admin invariants, revocation on delete.
- ADR-0008: auth required by default; the `no-auth` warning; the empty-store warning.
- ADR-0009: everything volatile; seeds from the command line.
- ADR-0010: ring buffer drained by the selector, record format, `log_dropped`.
- ADR-0017: `access/` is the only shared layer; pull model for settings; `log-level` is pushed down to `common/log` because `common/` cannot call up.
- ADR-0022: `struct credential_sink` lives in `access/`.
- Refinements of ADR-0010's record format, to be written into ADR-0010 in the PR of T6: the timestamp is the session start; the outcome field is `0x00`–`0x08`, `-` (no reply sent) or `auth-fail`; bytes outside `0x21`–`0x7E` in the username and requested name are written as `\xHH`. These stay inside ADR-0010's decision (fixed fields, never a space or newline), so they amend the ADR instead of replacing it.
- Entropy comes from `/dev/urandom`, read once. `getentropy` is not in POSIX.1-2008 (C-001) and is declared in different headers on glibc and macOS under `_POSIX_C_SOURCE=200809L`, so it would need a platform file for no gain. This is below the ADR bar and is recorded here.
- No new ADR.

## Test plan

Unit tests with `check`, in `tests/server/access/`, mirroring `src/` (ADR-0017). All of them run under `make test`, `make asan` and valgrind in CI (NFR-016, NFR-018).

| Test file | Covers |
|---|---|
| `sha256_test.c` | The five NIST FIPS 180-4 example vectors. Lengths 55, 56, 63, 64 and 65 against committed digests from `shasum -a 256`. Every message fed whole, byte by byte, and in seeded random splits; each must give the same digest. |
| `secret_test.c` | `secret_equal` on equal input, a difference in the first byte and in the last byte, and length 0. `secret_init_from` with a missing path and a 10-byte regular file fails, and closes its descriptor (checked by counting open descriptors). Two salts differ. `secret_wipe` zeroes. |
| `users_test.c` | Every users row of the edge-case table. Digests of the same password differ between two users. Authentication succeeds only with the right password. A fake owner records revoke calls and frees its session inside the callback, which ASan checks. Listing order through `users_next`, including names that are prefixes of each other. |
| `settings_test.c` | Defaults rendered for all twelve names. Every boundary: min, max, min-1, max+1. The malformed values of the edge-case table. Case-insensitive names. A failed set leaves the old value. `log-level` reaches `common/log`. The warning appears for `no-auth on` only when the non-loopback flag is set (the test reads the log through `common/log`'s test seam from 0002). |
| `metrics_test.c` | The snapshot names equal a literal copy of s5mp-v1 §5 in order. Peak tracking, gauge floors, reply bounds, resolve average and max, uptime with injected times. |
| `accesslog_test.c` | The formatter: the ADR-0010 example line byte for byte, then every formatting row of the edge-case table. The ring: drop-oldest with `log_dropped`, query windows before and after wrap. The drain: a real 0002 selector with an `AF_UNIX` socketpair whose sending side has the smallest `SO_SNDBUF` the platform accepts, and a reader that reads 1 byte per loop iteration. The reader must see exactly the appended records in order, and no callback may make more than one `write`. Then the reader closes, and the next drain gives `FAILED` with queries still answered. A detach restores `O_NONBLOCK` to its old value. |
| `seed_test.c` | Every seed row of the edge-case table. The password bytes in the spec are zeroed after success. The error carries no password. Both warnings. |

Integration through real sessions (authenticated `CONNECT`, a failed login written to the access log, `USER DEL` closing a live session, `LOG`, `METRICS`) belongs to the conformance and e2e suites of 0003 and 0005, which call these modules.
