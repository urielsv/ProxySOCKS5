# Management protocol and client

Tracking issue: #21

## Problem

An admin has no way to watch or change the **proxy** while it runs. The statement asks for **metrics** (§1.6), runtime changes to **users** and **settings** (§1.7), a documented monitoring and configuration protocol with a client application (§2.5), and uniform command-line handling for both programs (§2.7). `docs/rfc/s5mp-v1.md` (S5MP/1) defines the protocol; this spec builds its server side in `src/server/mgmt/` and the **management client** `socks5ctl` in `src/client/`. Both must keep the non-blocking guarantee (C-005), so a slow or hostile **management session** can never stall relaying, and the protocol's entry point must resist brute force from the start.

## Requirements covered

- FR-012: shutdown closes every **management session**.
- FR-020, FR-021, FR-022: **metrics** readable through `METRICS` and `METRICS USERS`.
- FR-030, FR-032, FR-033: **user store** changes through `USER ADD|DEL|PASSWD|ROLE` and `USERS`, with the admin invariants.
- FR-031, FR-034: **settings** read and changed through `SETTINGS`, `GET`, `SET`.
- FR-042: a failed `LOGIN` writes an **access record** without the password.
- FR-043: recent **access records** through `LOG`.
- FR-050: S5MP on its own listening address and port, covering FR-020–FR-043.
- FR-051: the RFC is finalized against the implementation.
- FR-052: versioned greeting, admin-only **authentication** before any other command.
- FR-053: `socks5ctl` covers every command.
- FR-054: watch mode (`-w`).
- FR-055: `socks5ctl` does all socket I/O on the selector (ADR-0020).
- NFR-003, NFR-007: fixed-size buffers, input split anywhere, partial writes and backpressure.
- NFR-006: one **management session** never delays another or any **session**.
- NFR-008: **management session** idle timeout (`mgmt-idle-timeout`).
- NFR-011: management bound to loopback by default, startup warning otherwise; passwords never echoed or logged.
- NFR-013: every line, token and argument validated at the boundary.
- NFR-014: `LOGIN` failure limit per **management session**, delay per client address, failure **metric**.
- NFR-015: **management sessions** share no buffers or per-connection state with **sessions**.
- NFR-016, NFR-017: sanitizer-clean, every descriptor and buffer released exactly once.
- NFR-019, NFR-020: POSIX utility conventions and option letters shared with `socks5d` (BR-010 baseline).

## Behaviour

### Listener and session lifecycle

1. THE management server MUST serve the listening descriptor that `socks5d`'s `main` opens on the management address (default `127.0.0.1:8080`, plaintext warning when not loopback: 0003 criterion 61), and MUST own and close that descriptor from then on (FR-050, NFR-011).
2. WHEN a connection is accepted THE **management session** MUST send `+OK S5MP/1 <server-version> ready` CRLF through the selector before reading any command, where `<server-version>` is `PROJECT_VERSION`, the string both programs print for `-v` (FR-052).
3. WHEN `max_sessions` (default 32) **management sessions** are open THE listener MUST accept a new connection and close it at once without a greeting, and existing **management sessions** and **sessions** MUST be unaffected (NFR-006, NFR-003).
4. WHEN `accept` fails with `EMFILE` or `ENFILE` THE listener MUST stop reading for 1 s, or until a **management session** closes, instead of spinning (NFR-010).
5. WHEN no byte is read or written on a **management session** for the `mgmt-idle-timeout` **setting** (read when the deadline is armed) THE session MUST send `-ERR STATE idle timeout` if no reply is in progress and the output buffer has room, then close; otherwise it MUST close without it (NFR-008).
6. WHEN the session closes after `QUIT`, the last allowed `LOGIN` failure or the idle timeout THE session MUST flush the queued reply through the selector, `shutdown(SHUT_WR)`, discard input until EOF and then close, with the whole sequence capped at 5 s (FR-015 pattern, NFR-008).
7. WHEN the peer sends EOF THE session MUST answer every complete line already received, discard a trailing partial line without a reply, and then close (NFR-007).
8. WHEN a read or write fails with `ECONNRESET`, `EPIPE` or another hard error THE session MUST close at once, without raising `SIGPIPE`, and release its descriptor and buffers exactly once (NFR-017).
9. WHEN `socks5d` receives `SIGINT` or `SIGTERM` THE management listener and every **management session** MUST be closed and released before the process exits with status 0 (FR-012, NFR-016).
10. THE `mgmt_sessions_current` **metric** MUST equal the number of open **management sessions**, and `fds_in_use` MUST count the management listener and every **management session** descriptor, at every point a command can observe them (FR-021).

### Line framing and parsing

11. THE line framer MUST treat CRLF and a bare LF as line terminators, and MUST produce the same lines and replies whether input arrives whole, one byte at a time, or split at random boundaries (NFR-003).
12. WHEN a line, counted up to and including its LF, would exceed 512 bytes THE session MUST answer `-ERR SYNTAX line too long` once, discard input up to and including the next LF, and then parse the following line normally (NFR-013, NFR-003).
13. WHEN a line is empty, or contains NUL or a CR that is not immediately before the LF, THE session MUST answer `-ERR SYNTAX` (NFR-013).
14. THE parser MUST match command keywords, subcommands (`ADD`, `DEL`, `PASSWD`, `ROLE`, `USERS`) and setting names case-insensitively and MUST treat usernames, roles and values case-sensitively (FR-050).
15. THE parser MUST split tokens on one or more spaces, ignoring leading and trailing spaces, except that a rest-of-line argument (the password of `LOGIN`, `USER ADD`, `USER PASSWD`) MUST be every byte after the single space that follows the preceding token, including further spaces (FR-030).
16. THE server MUST check a line in this order and answer with the first failure: unknown command or subcommand → `-ERR UNKNOWN`; not allowed in the current state → `-ERR STATE`; wrong number of arguments → `-ERR SYNTAX`; argument out of range or with invalid characters → `-ERR INVALID`; then execute (NFR-013).
17. THE server MUST answer every non-discarded line with exactly one reply, in the order the lines were received, including several lines sent in one segment (pipelining) (FR-050).

### Authentication

18. WHEN a **management session** is UNAUTHENTICATED THE server MUST accept only `LOGIN`, `HELP` and `QUIT` and MUST answer `-ERR STATE` to every other known command (FR-052).
19. WHEN `LOGIN <username> <password>` names an existing **user** with **role** `admin` and the right password THE server MUST answer `+OK welcome <username>` and move the session to AUTHENTICATED (FR-052).
20. WHEN the username is invalid (NFR-013), the password is empty or longer than 255 bytes, the **user** does not exist, the password is wrong, or the **role** is not `admin`, THE server MUST answer `-ERR AUTH` with the same text in every case (NFR-011, NFR-014).
21. WHEN `LOGIN` fails THE server MUST increment `mgmt_auth_failures`, write a failed-authentication **access record** with the username when it is valid and `-` otherwise, and log a `warn` line, never including the password (FR-042, NFR-011, NFR-014).
22. WHEN `LOGIN` fails THE server SHOULD delay its reply by 1 s for each earlier failure from the same client address within the last 60 s, capped at 10 s; during the delay the session MUST read nothing, other sessions MUST keep being served, and the idle deadline MUST NOT fire (NFR-014, NFR-006).
23. WHEN the failure is the `max_auth_failures`-th (default 3) in the same **management session** THE server MUST send its `-ERR AUTH` reply and close per criterion 6 (NFR-014).
24. WHEN `LOGIN` arrives in AUTHENTICATED state THE server MUST answer `-ERR STATE`; WHEN `LOGIN` has fewer than two arguments THE server MUST answer `-ERR SYNTAX` without counting a failure (FR-052).
25. WHEN the logged-in **user** is deleted or demoted to `user` (the **user store** revokes its **management sessions**, 0004 criteria 14–15) THE revoked session MUST finish the reply in progress, if any, then send `-ERR AUTH revoked` unless that reply was the revoking command's own, and close per criterion 6; it MUST NOT execute another command (NFR-011, FR-032).

### Commands

26. `HELP` MUST answer a multi-line reply with one synopsis line per command of S5MP/1 §4, in any state (FR-053).
27. `QUIT` MUST answer `+OK bye` and close per criterion 6, in any state (FR-050).
28. `METRICS` MUST answer a multi-line `<name> <value>` body with every **metric** of S5MP/1 §5, in the RFC's order, values taken from one snapshot at the moment the command runs (FR-020, FR-021, FR-022).
29. `METRICS USERS` MUST answer a multi-line `<username> <bytes-up> <bytes-down> <sessions-total>` body sorted by username (FR-021).
30. `USERS` MUST answer a multi-line `<username> <role> <open-sessions>` body sorted by username, without any password or hash; a **user** added or deleted while the body is being sent MUST NOT cause a duplicate or out-of-order line (FR-030, NFR-011).
31. `USER ADD <username> <role> <password>` MUST answer `+OK` and add the **user**, or `-ERR EXISTS`, `-ERR INVALID` (username, role or password outside S5MP/1 §2), or `-ERR LIMIT` (user store full) without changing the store (FR-030, NFR-013).
32. `USER DEL <username>` MUST answer `+OK closed <n> sessions`, where `n` is the count of sessions the **user store** revoked (SOCKS sessions are kept, and not counted, when `keep-sessions-on-delete` is on), or `-ERR NOTFOUND`, or `-ERR DENIED` when the target is the logged-in **user** or the last admin (FR-030, FR-032, FR-033).
33. `USER PASSWD <username> <password>` MUST answer `+OK` or `-ERR NOTFOUND` or `-ERR INVALID`; `USER ROLE <username> <role>` MUST answer `+OK` or `-ERR NOTFOUND`, `-ERR INVALID`, or `-ERR DENIED` when it would demote the last admin (FR-030, FR-033).
34. `SETTINGS` MUST answer a multi-line `<name> <value>` body with every **setting** of S5MP/1 §6 in the RFC's order (FR-031).
35. `GET <name>` MUST answer `+OK <value>` or `-ERR UNKNOWN`; `SET <name> <value>` MUST validate the whole value against S5MP/1 §6 and either apply it and answer `+OK <name> <new-value>` in canonical form, or answer `-ERR UNKNOWN` or `-ERR INVALID` and change nothing (FR-031, FR-034, NFR-013).
36. `LOG [<n>]` MUST answer a multi-line reply with the last `n` **access records** (default 20, `1 ≤ n ≤ 1000`), oldest first, in the ADR-0010 format; `n` outside the range or not a plain decimal number MUST get `-ERR INVALID` (FR-043).
37. WHEN a record queued for a `LOG` reply is evicted from the ring before it is sent THE body MUST skip it and continue with the next available record, still ending with `.` (FR-043, NFR-003).
38. `CREDS [<n>]` MUST answer `-ERR UNKNOWN` in D1 (BR-011).
39. Passwords and password hashes MUST NOT appear in any reply or operational log line, and THE session MUST wipe the line buffer with `secret_wipe` (0004) after executing `LOGIN`, `USER ADD` or `USER PASSWD` (NFR-011).

### Replies on the wire

40. THE server MUST end every reply line with CRLF, MUST prefix a body line beginning with `.` with one extra `.`, and MUST end a multi-line body with `.` CRLF (FR-050).
41. A reply line MUST NOT exceed 1024 bytes after dot-stuffing and before its CRLF (the longest **access record**, `ACCESSLOG_LINE_MAX` in 0004, must fit), and a multi-line body MUST NOT exceed 1000 lines (NFR-003).
42. THE server MUST produce multi-line bodies incrementally into the session's fixed output buffer, generating a line only when the buffer has room for a full one, and MUST stop reading new input while the output buffer cannot take the next reply (NFR-003, NFR-007).
43. A **management session** whose peer stops reading MUST NOT delay any other **management session** or **session** (NFR-006, NFR-015).
44. Each **management session** MUST own its input, line and output buffers and its state; the mgmt modules MUST hold no static mutable state and MUST NOT include `src/server/socks5/` headers (NFR-015, ADR-0017).

### Management client `socks5ctl`

45. `socks5ctl [-L <addr>] [-P <port>] [-u <user>:<pass>] <command> [<arg>...]` MUST join the operands with single spaces into one S5MP command line, log in, send it, print the reply and exit; `-L` defaults to `127.0.0.1` and `-P` to `8080`, the same letters and meaning as `socks5d` (FR-053, NFR-019, NFR-020).
46. `-h` MUST print usage to stdout and exit 0; `-v` MUST print the version and exit 0 (NFR-019).
47. THE client MUST take credentials from `-u <user>:<pass>`, split at the first `:`, or else from `S5MP_USER` and `S5MP_PASS`; `-u` MUST take precedence; missing or invalid credentials MUST be a usage error (FR-053, NFR-011).
48. THE client MUST accept only a numeric `-L` address (IPv4 or IPv6, `AI_NUMERICHOST`) and a port in 1–65535; anything else, an operand containing CR or LF, a command line or `LOGIN` line longer than 510 bytes before CRLF, or a missing command MUST be a usage error (NFR-013, ADR-0020).
49. THE client MUST check that the greeting's second token is `S5MP/1` and otherwise exit with the protocol-error status (FR-052).
50. WHEN the reply is `+OK` THE client MUST print the status text (single-line) or the dot-unstuffed body lines (multi-line) to stdout and exit 0; WHEN the reply is `-ERR`, including a failed `LOGIN`, it MUST print the code and text to stderr and exit 1 (FR-053).
51. THE client MUST exit 2 on a usage error and 3 on a connection failure, timeout (10 s per step), malformed reply or premature close (FR-053).
52. `-w <seconds>` (1–3600) MUST log in once and send `METRICS` every `<seconds>`, printing each body followed by an empty line, until `SIGINT`, then send `QUIT` and exit 0; `-w` with a command operand MUST be a usage error (FR-054).
53. Every connect, read and write of `socks5ctl` MUST go through the selector by subscription, including the non-blocking connect (`EINPROGRESS` then `SO_ERROR`); the client MUST NOT start the resolver pool (FR-055, C-005).
54. THE client MUST print body lines as they arrive and MUST NOT buffer a whole reply (NFR-003).
55. THE client MUST NOT print the password anywhere, including in error messages, and MUST wipe its copies of the password and the `LOGIN` line once that line is written (NFR-011).

### RFC finalization

56. `docs/rfc/s5mp-v1.md` MUST describe exactly what criteria 1–55 implement, and every example in it MUST be replayed by a conformance test against the running **proxy**, byte for byte except the version token and the access-record lines, which are matched against the ADR-0010 field pattern (FR-051).

## Edge cases

| Case | Criterion / test |
|---|---|
| Line of exactly 512 bytes (510 + CRLF, or 511 + LF) is accepted; 513 is rejected | 12, `mgmt_line_test` |
| `LOGIN` or `USER ADD` with a 255-byte username and a 255-byte password exceeds 512 bytes: server answers `line too long`, client refuses before connecting | 12, 48, `mgmt_line_test`, `ctl_args_test` |
| An overlong line never followed by LF: one error, input discarded, idle timer still reset by bytes | 12, 5, `mgmt_line_test`, conformance |
| CRLF split between two reads; CR at the end of a full 512-byte buffer | 11, 12, `mgmt_line_test` |
| Bare CR inside a line, NUL byte, empty line, line of only spaces | 13, `mgmt_parse_test` |
| `login ROOT pw` vs `LOGIN root pw` (keyword vs username case) | 14, `mgmt_commands_test` |
| `LOGIN root  two  spaces ` keeps `" two  spaces "` as the password | 15, `mgmt_parse_test` |
| `METRICS` before `LOGIN` → `STATE`; `FOO` before `LOGIN` → `UNKNOWN`; `USER` alone → `SYNTAX`; `USER FOO x` → `UNKNOWN` | 16, 18, `mgmt_commands_test` |
| Several commands in one segment, including `QUIT` in the middle (later lines discarded) | 17, 27, `mgmt_session_test` |
| Pipelined lines behind a delayed `LOGIN` failure are answered only after the delay | 17, 22, `mgmt_session_test` |
| Third failure closes even when more lines are queued | 23, conformance |
| Failures from a new connection on the same address keep growing the delay; delay stops after 60 s quiet | 22, `mgmt_authlimit_test` |
| IPv4-mapped IPv6 peer counted as the same address as its IPv4 form | 22, `mgmt_authlimit_test` |
| Limiter table full: entry with the oldest failure is evicted | 22, `mgmt_authlimit_test` |
| Non-admin user with the right password, unknown user, invalid username: identical `-ERR AUTH` | 20, `mgmt_commands_test` |
| Admin deleted or demoted by another session while logged in, idle or mid-reply; admin demotes themselves | 25, `mgmt_session_test` |
| `USER DEL` self, `USER DEL` / `USER ROLE ... user` on the last admin | 32, 33, `mgmt_commands_test` |
| Username `.` or `.x` in `USERS` and `METRICS USERS` bodies (dot-stuffing) | 40, `mgmt_wire_test`, conformance |
| `USER ADD` with username containing `:`, a space via extra tokens, 256 bytes, role `Admin` | 31, `mgmt_commands_test` |
| `SET max-clients 0`, `65536`, `10x`, `+5`, `010`; `SET no-auth ON` (value case-sensitive) | 35, `mgmt_commands_test` |
| `LOG 0`, `LOG 1001`, `LOG -1`, `LOG` with an empty ring, `LOG 1000` with fewer records | 36, `mgmt_commands_test` |
| Records evicted while a `LOG 1000` body drains to a slow reader | 37, `mgmt_reply_test` |
| Longest possible access record (255-byte user, 255-byte domain, IPv6 addresses) fits one reply line | 41, `mgmt_wire_test` |
| Peer never reads a `LOG 1000` reply; tiny `SO_SNDBUF` forces partial writes | 42, 43, `mgmt_session_test`, conformance isolation test |
| Peer resets mid-reply; peer half-closes after pipelining | 7, 8, `mgmt_session_test` |
| 33rd management connection | 3, conformance |
| Shutdown while a session is in the `LOGIN` delay | 9, `mgmt_session_test` (valgrind clean) |
| Client: `-u alice` (no `:`), `-u :pw`, `-u alice:pa:ss` (password `pa:ss`), env only, both | 47, `ctl_args_test` |
| Client: `-L localhost` (not numeric), `-P 0`, `-P 65536`, `-w 0`, `-w 2 USERS` | 48, 52, `ctl_args_test` |
| Client: greeting `+OK S5MP/2 ...`, server closes mid-body, reply line over 1024 bytes | 49, 51, `ctl_reply_test`, e2e |
| Client: connection refused, server that accepts and never greets (timeout) | 51, e2e |

## Out of scope

- TLS for S5MP (`docs/extensions.md`, ADR-0006).
- `CREDS` beyond `-ERR UNKNOWN` and the credential-record ring: D2 (FR-062, BR-011); the command keyword is reserved now.
- Persisting users or settings (ADR-0009).
- Name resolution in `socks5ctl`: numeric addresses only (ADR-0020).
- Final option letters: they follow the course staff's arguments document (BR-010); option parsing is isolated in `ctl_args` so the letters can change in one place.
- The user store, settings table, metrics and access-log ring themselves (spec 0004); this spec only consumes them. The no-auth warning on `SET no-auth on` belongs to the settings module (0004).
- Interactive or stdin-driven client mode (ADR-0020).
