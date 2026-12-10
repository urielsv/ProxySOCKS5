# S5MP/1: SOCKS5 Proxy Management Protocol, version 1

Status: D1, final for the first delivery. It describes what `src/server/mgmt/` and `socks5ctl` implement (spec 0005), and `tools/conformance/test_mgmt_rfc_examples.py` replays its examples against the running proxy. Requirements: FR-020–FR-055, NFR-013–NFR-015. Decisions: ADR-0006, ADR-0007, ADR-0019, ADR-0020.

The key words MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are to be interpreted as described in RFC 2119.

## 1. Overview

S5MP is a line-based text protocol over TCP in the style of POP3. A **management client** opens a **management session**, receives a greeting, authenticates as an admin, then sends commands one per line and reads one reply per command. It lets an admin read **metrics**, query **access records**, manage the **user store** and change **settings** while the **proxy** runs.

The server listens on `127.0.0.1:8080` by default. The protocol is plaintext; see section 9.

## 2. Conventions

- **Lines** are ASCII and end in CRLF. A server MUST accept a bare LF as the end of a line.
- A **request line**, counted up to and including its LF, MUST NOT exceed 512 bytes. The limit covers the whole line, so it also bounds credentials together: in `LOGIN` with CRLF, username and password fit in at most 503 bytes combined, and in `USER ADD` and `USER PASSWD` a little less. A longer line gets `-ERR SYNTAX line too long` once; the server discards input up to and including the next LF and then reads the following line normally.
- A line that is empty, or that holds a NUL or a CR anywhere but immediately before the LF, gets `-ERR SYNTAX`.
- A **reply line** MUST NOT exceed 1024 bytes after dot-stuffing and before its CRLF, which holds the longest access record. A multi-line body MUST NOT exceed 1000 lines.
- **Tokens** are separated by one or more spaces; leading and trailing spaces are ignored. Command keywords, subcommands (`USERS`, `ADD`, `DEL`, `PASSWD`, `ROLE`) and setting names are case-insensitive; usernames, roles and values are case-sensitive.
- The **rest-of-line** argument (marked `<…rest>` below) is every byte after the single space that follows the preceding token, up to the line terminator, including further spaces. It is used for passwords.
- A **username** is 1–255 bytes of printable ASCII (`0x21`–`0x7E`) excluding `:` (NFR-013). A **password** is 1–255 bytes excluding CR, LF and NUL.
- A **role** is `user` or `admin`.

### 2.1 Replies

Every line the server does not discard gets exactly one reply, in the order the lines arrived, also when a client sends several lines in one segment (pipelining).

```text
single-line:  "+OK" [SP text] CRLF
              "-ERR" SP code [SP text] CRLF
multi-line:   "+OK" [SP text] CRLF *( line CRLF ) "." CRLF
```

In a multi-line reply, any line that begins with `.` is sent with one extra leading `.` (dot-stuffing), and the client removes it. The status line does not say whether a body follows: a successful reply to `HELP`, `METRICS`, `METRICS USERS`, `USERS`, `SETTINGS` or `LOG` always has a body, and every other reply never has one. A `-ERR` reply is always a single line.

### 2.2 Error codes

| Code | Meaning |
|---|---|
| `AUTH` | Authentication failed, the user is not an admin, or the session was revoked |
| `STATE` | Command not allowed in the current state (for example before `LOGIN`), or the idle timeout |
| `SYNTAX` | Malformed line, wrong number of arguments, or line too long |
| `UNKNOWN` | Unknown command, subcommand or setting name |
| `INVALID` | An argument is out of range or has invalid characters |
| `NOTFOUND` | The user does not exist |
| `EXISTS` | The user already exists |
| `DENIED` | The change would break an invariant (last admin, deleting yourself) |
| `LIMIT` | A capacity limit was reached (user store full) |
| `INTERNAL` | The server failed for a reason not caused by the request |

The server checks a line in this order and answers with the first failure: unknown command or subcommand (`UNKNOWN`), not allowed in the current state (`STATE`), wrong number of arguments (`SYNTAX`), argument out of range or with invalid characters (`INVALID`). Only then does it execute the command. An unauthenticated client therefore learns nothing about argument syntax.

The text after the code is for humans and MAY change between versions; clients MUST act on the code only.

## 3. Session lifecycle

```text
connect ─► greeting ─► UNAUTHENTICATED ─► LOGIN ok ─► AUTHENTICATED ─► QUIT ─► close
                         │  3 failed LOGINs ──────────────────────────────────► close
                         │                  user deleted or demoted ──────────► close
                         └─ idle mgmt-idle-timeout, from any state ───────────► close
```

The server serves at most 32 management sessions at once. It accepts a 33rd connection and closes it at once, without a greeting; other management sessions and SOCKS sessions are unaffected.

When a session ends after `QUIT`, the last allowed `LOGIN` failure, the idle timeout or a revocation, the server sends the queued reply, shuts down its sending side, discards input until the client closes, and then closes; the whole sequence takes at most 5 s. When the client closes first, the server answers every complete line already received, drops a trailing partial line without a reply, and closes.

### 3.1 Greeting

On accept the server sends:

```text
+OK S5MP/1 <server-version> ready
```

`<server-version>` is the string `socks5d -v` prints. A client MUST check that the second token is `S5MP/1` and MUST close otherwise. A future incompatible version changes this token.

### 3.2 Authentication

```text
LOGIN <username> <password…rest>
```

Allowed only when UNAUTHENTICATED; in AUTHENTICATED it gets `-ERR STATE`. Before `LOGIN` succeeds the server accepts only `LOGIN`, `HELP` and `QUIT`. A `LOGIN` with fewer than two arguments gets `-ERR SYNTAX` and does not count as a failure. Because of the 512-byte line limit, a 255-byte username and a 255-byte password do not fit together (section 2).

On success: `+OK welcome <username>`. If the username is invalid, the password is empty or longer than 255 bytes, the user does not exist, the password is wrong, or the user's role is not `admin`, the server answers `-ERR AUTH` with the same text in every case. Each failure:

- increments `mgmt_auth_failures`, writes an `auth-fail` access record with the username when it is valid and `-` otherwise, and logs a `warn` line; none of them holds the password;
- is delayed by one second for each earlier failure from the same client address within the last 60 s, capped at 10 s. An IPv4 address and its IPv4-mapped IPv6 form count as one address. During the delay the server reads nothing from that session and the idle timeout does not fire; the delay is a timer, so other sessions keep being served;
- closes the session after the reply when it is the third failure in that session (NFR-014). The limit is a server constant, not a setting.

When the logged-in user is deleted or demoted to `user`, the session is revoked: the server finishes the reply in progress, if any, then sends `-ERR AUTH revoked` and closes, and it executes no further command. The notice is not sent when the reply in progress was the revoking command's own, as when an admin demotes themselves.

### 3.3 Idle timeout

The server closes a session after the `mgmt-idle-timeout` setting (default 300 s) with no byte read or written, from any state. It first sends `-ERR STATE idle timeout` when no reply is in progress and its output buffer has room; otherwise it closes without it.

## 4. Commands

All commands except `LOGIN`, `QUIT` and `HELP` require AUTHENTICATED; otherwise `-ERR STATE`.

| Command | Reply |
|---|---|
| `HELP` | Multi-line: one synopsis per command of this table, in any state |
| `QUIT` | `+OK bye`, then the server closes, in any state |
| `METRICS` | Multi-line `<name> <value>` (section 5) |
| `METRICS USERS` | Multi-line `<username> <bytes-up> <bytes-down> <sessions-total>`, sorted by username |
| `USERS` | Multi-line `<username> <role> <open-sessions>`, sorted by username |
| `USER ADD <username> <role> <password…rest>` | `+OK`, or `EXISTS`, `INVALID`, `LIMIT` |
| `USER DEL <username>` | `+OK closed <n> sessions`, or `NOTFOUND`, `DENIED` |
| `USER PASSWD <username> <password…rest>` | `+OK`, or `NOTFOUND`, `INVALID` |
| `USER ROLE <username> <role>` | `+OK`, or `NOTFOUND`, `INVALID`, `DENIED` |
| `SETTINGS` | Multi-line `<name> <value>` for every setting, in the order of section 6 |
| `GET <name>` | `+OK <value>`, or `UNKNOWN` |
| `SET <name> <value>` | `+OK <name> <new-value>`, or `UNKNOWN`, `INVALID` |
| `LOG [<n>]` | `+OK <k> records`, then the last `n` access records, oldest first, in the format of ADR-0010 |
| `CREDS [<n>]` | Second delivery: the last `n` credential records. In D1: `-ERR UNKNOWN` |

`METRICS` takes every value from one snapshot taken when the command runs. `USERS` never lists a password or hash; a user added or deleted while its body is being sent causes no duplicate or out-of-order line.

`USER DEL` and `USER ROLE` answer `-ERR DENIED` when the change would leave no admin, and `USER DEL` answers `-ERR DENIED` when the target is the logged-in user (FR-033). `USER DEL` closes the user's open sessions unless the `keep-sessions-on-delete` setting is on (FR-032); `<n>` counts the sessions it closed; SOCKS sessions kept by that setting are not counted. Deleting or demoting a user also revokes that user's management sessions (section 3.2). Passwords never appear in any reply.

`SET` validates the whole value against section 6 before changing anything and answers the new value in canonical form, for example `on` for a boolean.

`LOG` takes `n` as a plain decimal number from 1 to 1000 (default 20); anything else gets `-ERR INVALID`. `<k>` is the number of records the body covers: the last `n` written before the command ran, or fewer when the ring holds fewer. A record overwritten in the ring before it is sent is skipped, so the body can hold fewer than `<k>` lines; it still ends with `.`.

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
| `fds_in_use` | gauge | Open file descriptors, including the management listener and sessions |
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

Turning `no-auth` on while the proxy listens on a non-loopback address also logs a warning (ADR-0008).

## 7. Example

The proxy was started with `-a 'root:s3cret pass' -u alice:wonderland`; alice has relayed one connection, and someone tried the SOCKS password of a user named mallory.

```text
S: +OK S5MP/1 1.0.0 ready
C: LOGIN root s3cret pass
S: +OK welcome root
C: LOG 2
S: +OK 2 records
S: 2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
S: 2026-12-04T15:02:15Z mallory 192.0.2.9:40112 - - auth-fail 0 0 0.000
S: .
C: USER ADD bob user hunter2
S: +OK
C: SET connect-timeout 3
S: +OK connect-timeout 3
C: GET no-auth
S: +OK off
C: QUIT
S: +OK bye
```

## 8. Management client

```text
socks5ctl [-L <address>] [-P <port>] [-u <user>:<pass>] <command> [<arg>...]
socks5ctl [-L <address>] [-P <port>] [-u <user>:<pass>] -w <seconds>
socks5ctl -h | -v
```

`socks5ctl` joins its operands with single spaces into one command line, logs in, sends it, prints the reply and closes. It prints a single-line `+OK` reply's text, or a body's lines with dot-stuffing removed as they arrive, to stdout. On `-ERR`, including a failed `LOGIN`, it prints the code and text to stderr.

- `-L` takes a numeric IPv4 or IPv6 address (default `127.0.0.1`) and `-P` a port from 1 to 65535 (default `8080`), the same letters and meaning as in `socks5d`. Host names are not resolved.
- Credentials come from `-u <user>:<pass>`, split at the first `:`, or else from the `S5MP_USER` and `S5MP_PASS` environment variables, so they don't have to appear in shell history; `-u` wins. The client never prints the password.
- `-w <seconds>` (watch, 1–3600) logs in once and sends `METRICS` every `<seconds>`, printing each body followed by an empty line, until `SIGINT`; then it sends `QUIT` and exits 0. `-w` with a command is a usage error.
- `-h` prints usage and `-v` the version, both to stdout, and exit 0.
- The client refuses, as a usage error and before connecting, missing or invalid credentials, a missing command, an operand holding CR or LF, and a command or `LOGIN` line longer than 510 bytes before CRLF.
- Each network step (connect, greeting, each reply) times out after 10 s.

Exit status: 0 on `+OK`; 1 on `-ERR`; 2 on a usage error; 3 when it cannot connect, a step times out, the greeting is not `S5MP/1`, a reply is malformed, or the connection closes mid-reply.

## 9. Security considerations

- Everything, including the `LOGIN` password, travels in cleartext. The default loopback bind, and the loopback deny for SOCKS destinations (ADR-0019), keep it off the network. Binding elsewhere logs a warning. TLS is an extension (`docs/extensions.md`).
- Only admins may log in. Failed logins are limited per session, delayed per client address and recorded (section 3.2).
- Inputs are validated before any change (section 2), so access records and replies cannot be injected with CR, LF or spaces. The server wipes the line buffer after `LOGIN`, `USER ADD` and `USER PASSWD`.
- Management sessions share no buffers or state with SOCKS sessions (NFR-015), and every reply goes through the non-blocking selector, so a slow management client cannot stall the proxy or another management session.
