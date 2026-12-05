# S5MP/1: SOCKS5 Proxy Management Protocol, version 1

Status: draft for the first delivery. Requirements: FR-020–FR-055, NFR-013–NFR-015. Decisions: ADR-0006, ADR-0007, ADR-0019, ADR-0020.

The key words MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are to be interpreted as described in RFC 2119.

## 1. Overview

S5MP is a line-based text protocol over TCP in the style of POP3. A **management client** opens a **management session**, receives a greeting, authenticates as an admin, then sends commands one per line and reads one reply per command. It lets an admin read **metrics**, query **access records**, manage the **user store** and change **settings** while the **proxy** runs.

The server listens on `127.0.0.1:8080` by default. The protocol is plaintext; see section 9.

## 2. Conventions

- **Lines** are ASCII and end in CRLF. A server MUST accept a bare LF as the end of a line. A request line, including its terminator, MUST NOT exceed 512 bytes; a `LOGIN` or `USER` command whose username and password together do not fit is rejected as too long. A reply line MUST NOT exceed 1024 bytes before its CRLF, which holds the longest access record.
- **Tokens** are separated by one or more spaces. Command keywords and setting names are case-insensitive; usernames and values are case-sensitive.
- The **rest-of-line** argument (marked `<…rest>` below) is everything after the preceding token and its single separating space, up to the line terminator. It is used for passwords, which may contain spaces.
- A **username** is 1–255 bytes of printable ASCII (`0x21`–`0x7E`) excluding `:` (NFR-013). A **password** is 1–255 bytes excluding CR, LF and NUL.
- A **role** is `user` or `admin`.

### 2.1 Replies

Every command gets exactly one reply.

```text
single-line:  "+OK" [SP text] CRLF
              "-ERR" SP code [SP text] CRLF
multi-line:   "+OK" [SP text] CRLF *( line CRLF ) "." CRLF
```

In a multi-line reply, any line that begins with `.` is sent with one extra leading `.` (dot-stuffing), and the client removes it. Multi-line bodies MUST NOT exceed 1000 lines. The status line does not say whether a body follows: a successful reply to `HELP`, `METRICS`, `METRICS USERS`, `USERS`, `SETTINGS`, `LOG` or `CREDS` always has a body, and every other reply, including any `-ERR`, never has one.

### 2.2 Error codes

| Code | Meaning |
|---|---|
| `AUTH` | Authentication failed, or the user is not an admin |
| `STATE` | Command not allowed in the current state (for example before `LOGIN`) |
| `SYNTAX` | Malformed line, wrong number of arguments, or line too long |
| `UNKNOWN` | Unknown command or setting name |
| `INVALID` | An argument is out of range or has invalid characters |
| `NOTFOUND` | The user does not exist |
| `EXISTS` | The user already exists |
| `DENIED` | The change would break an invariant (last admin, deleting yourself) |
| `LIMIT` | A capacity limit was reached (user store full) |
| `INTERNAL` | The server failed for a reason not caused by the request |

The text after the code is for humans and MAY change between versions; clients MUST act on the code only.

## 3. Session lifecycle

```text
connect ─► greeting ─► UNAUTHENTICATED ─► LOGIN ok ─► AUTHENTICATED ─► QUIT ─► close
                         │  3 failed LOGINs ─────────────────────────────────► close
                         └─ idle 300 s, from any state ──────────────────────► close
```

### 3.1 Greeting

On accept the server sends:

```text
+OK S5MP/1 <server-version> ready
```

A client MUST check that the second token is `S5MP/1` and MUST close otherwise. A future incompatible version changes this token.

### 3.2 Authentication

```text
LOGIN <username> <password…rest>
```

Allowed only when UNAUTHENTICATED. On success: `+OK welcome <username>`. If the credentials are wrong or the user's role is not `admin`, the server answers `-ERR AUTH` with no hint of which; after the third failure in a session it answers and closes (NFR-014). The server SHOULD delay each failure reply by one second per previous failure from the same client address within the last minute, capped at 10 s. The delay is a timer, so other sessions keep being served. Every failure is counted in `mgmt_auth_failures`.

### 3.3 Idle timeout and limits

The server closes a session idle for the `mgmt-idle-timeout` setting (default 300 s), sending `-ERR STATE idle timeout` first when it can. A line longer than 512 bytes gets `-ERR SYNTAX line too long`, and the server discards input up to the next LF.

## 4. Commands

All commands except `LOGIN`, `QUIT` and `HELP` require AUTHENTICATED; otherwise `-ERR STATE`.

| Command | Reply |
|---|---|
| `HELP` | Multi-line: one command synopsis per line |
| `QUIT` | `+OK bye`, then the server closes |
| `METRICS` | Multi-line `<name> <value>` (section 5) |
| `METRICS USERS` | Multi-line `<username> <bytes-up> <bytes-down> <sessions-total>`, sorted by username |
| `USERS` | Multi-line `<username> <role> <open-sessions>`, sorted by username |
| `USER ADD <username> <role> <password…rest>` | `+OK`, or `EXISTS`, `INVALID`, `LIMIT` |
| `USER DEL <username>` | `+OK closed <n> sessions`, or `NOTFOUND`, `DENIED` |
| `USER PASSWD <username> <password…rest>` | `+OK`, or `NOTFOUND`, `INVALID` |
| `USER ROLE <username> <role>` | `+OK`, or `NOTFOUND`, `INVALID`, `DENIED` |
| `SETTINGS` | Multi-line `<name> <value>` for every setting (section 6) |
| `GET <name>` | `+OK <value>`, or `UNKNOWN` |
| `SET <name> <value>` | `+OK <name> <new-value>`, or `UNKNOWN`, `INVALID` |
| `LOG [<n>]` | Multi-line: the last `n` access records, oldest first (default 20, maximum 1000), in the format of ADR-0010 |
| `CREDS [<n>]` | Second delivery: the last `n` credential records. In D1: `-ERR UNKNOWN` |

`USER DEL` and `USER ROLE` answer `-ERR DENIED` when the change would leave no admin, and `USER DEL` answers `-ERR DENIED` when the target is the logged-in user (FR-033). `USER DEL` closes the user's open sessions unless the `keep-sessions-on-delete` setting is on (FR-032). Passwords never appear in any reply.

## 5. Metrics

Values are unsigned decimal integers. Counters only grow; gauges go up and down. All reset when the proxy restarts (FR-022).

| Name | Kind | Meaning |
|---|---|---|
| `uptime_seconds` | gauge | Seconds since start |
| `sessions_total` | counter | Sessions accepted (FR-020a) |
| `sessions_current` | gauge | Open sessions (FR-020b) |
| `sessions_peak` | gauge | Highest `sessions_current` so far |
| `sessions_rejected_max_clients` | counter | Connections closed by the max-clients limit |
| `bytes_client_to_destination` | counter | Relayed bytes (FR-020c) |
| `bytes_destination_to_client` | counter | Relayed bytes (FR-020c) |
| `auth_success`, `auth_failure` | counter | SOCKS authentications |
| `mgmt_sessions_current` | gauge | Open management sessions |
| `mgmt_auth_failures` | counter | Failed `LOGIN`s |
| `reply_00` … `reply_08` | counter | Replies sent, per reply code |
| `connect_attempts`, `connect_fallbacks` | counter | Connection attempts; requests that needed more than one |
| `resolve_total`, `resolve_failures` | counter | Name resolutions |
| `resolve_latency_ms_avg`, `resolve_latency_ms_max` | gauge | Name resolution latency |
| `fds_in_use` | gauge | Open file descriptors |
| `log_dropped` | counter | Access records dropped because the ring was full (ADR-0010) |

Per-user byte counts are in `METRICS USERS` (section 4).

## 6. Settings

| Name | Type | Default | Range | Applies to |
|---|---|---|---|---|
| `no-auth` | bool (`on`/`off`) | `off` | | new sessions (ADR-0008) |
| `allow-loopback` | bool | `off` | | new connection attempts (ADR-0019) |
| `max-clients` | int | 1000 | 1–65535 | new accepts (NFR-009) |
| `io-buffer-size` | bytes | 4096 | 512–65536 | new sessions (NFR-024) |
| `handshake-timeout` | seconds | 10 | 1–600 | new sessions |
| `resolve-timeout` | seconds | 5 | 1–60 | new resolutions |
| `connect-timeout` | seconds | 5 | 1–60 | new attempts |
| `idle-timeout` | seconds | 300 | 1–86400 | next idle check |
| `mgmt-idle-timeout` | seconds | 300 | 10–86400 | next idle check |
| `log-level` | `error` `warn` `info` `debug` | `info` | | immediately (NFR-021) |
| `keep-sessions-on-delete` | bool | `off` | | next `USER DEL` |
| `dissectors` | bool | `on` | | sessions entering relay (D2, FR-061) |

`SET` validates the whole value before changing anything. Turning `no-auth` on while the proxy listens on a non-loopback address also logs a warning (ADR-0008).

## 7. Example

```text
S: +OK S5MP/1 1.0.0 ready
C: LOGIN root s3cret pass
S: +OK welcome root
C: USER ADD alice user hunter2
S: +OK
C: SET connect-timeout 3
S: +OK connect-timeout 3
C: LOG 2
S: +OK 2 records
S: 2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
S: 2026-12-04T15:02:15Z - 192.0.2.9:40112 - - 0x01 0 0 0.002
S: .
C: QUIT
S: +OK bye
```

## 8. Management client

`socks5ctl` sends one command from its arguments and prints the reply body to stdout. Exit status: 0 on `+OK`; 1 on `-ERR`, with the code and text on stderr; 2 on a usage error; 3 when it cannot connect, the greeting is not `S5MP/1`, or the connection fails mid-reply. `-w <seconds>` (watch) repeats `METRICS` until `SIGINT`. Credentials come from `-u <user>:<pass>` or the `S5MP_USER` / `S5MP_PASS` environment variables, so they don't have to appear in shell history. The exact option letters follow the course staff's arguments document (BR-010).

## 9. Security considerations

- Everything, including the `LOGIN` password, travels in cleartext. The default loopback bind, and the loopback deny for SOCKS destinations (ADR-0019), keep it off the network. Binding elsewhere logs a warning. TLS is an extension (`docs/extensions.md`).
- Only admins may log in. Failed logins are limited and delayed (section 3.2).
- Inputs are validated before any change (section 2), so access records and replies cannot be injected with CR, LF or spaces.
- Management sessions share no buffers or state with SOCKS sessions (NFR-015), and every reply goes through the non-blocking selector, so a slow management client cannot stall the proxy.
