# Access and accounting

Tracking issue: TBD

## Problem

The SOCKS session (0003) and the management protocol (0005) both need the same shared state: who may log in and with which **role**, the runtime **settings**, the **metrics**, and the **access log**. ADR-0017 puts all of it in `src/server/access/`, the only place where `socks5/` and `mgmt/` meet. Nothing there exists yet. Without it, authentication cannot be checked, the admin invariants cannot be enforced, metric names and setting ranges have no single source that matches `docs/rfc/s5mp-v1.md`, and access records have no non-blocking path to their sink. This spec builds `access/` as plain modules, testable without sockets, plus the command-line seeding of the **user store** at startup.

## Requirements covered

- FR-020: historical sessions, current sessions, total bytes relayed.
- FR-021: peak sessions, bytes per direction and per **user**, auth successes and failures, per reply code counts, resolution latency, connection attempts and fallbacks, descriptors in use, uptime.
- FR-022: metrics are volatile.
- FR-030: add, delete, list users, change password and role at runtime (store side; the commands are 0005).
- FR-031: runtime-changeable settings (storage, validation and the pull model; the commands are 0005).
- FR-032: deleting a user closes their open sessions unless `keep-sessions-on-delete` is on.
- FR-033: the last admin cannot be deleted or demoted; an admin cannot delete themselves.
- FR-034: users and settings are volatile and seeded from the command line.
- FR-040: an **access record** for every session that reaches the **request** (record and log side; the call sites are 0003).
- FR-041: access record fields and format (ADR-0010).
- FR-042: an access record for every failed authentication, without the password.
- FR-043: the most recent access records can be queried (log side; `LOG` is 0005).
- NFR-007: the log drain handles partial writes and never blocks.
- NFR-008, NFR-009, NFR-024: timeout, max-clients and buffer-size defaults, as settings.
- NFR-011: salted SHA-256, constant-time compare, passwords never logged, listed or echoed.
- NFR-013: usernames, passwords, setting values and command-line seeds validated at the boundary.
- NFR-017: every store and log resource released exactly once.
- NFR-021: the `log-level` setting drives the operational log.
- BR-010: option parsing for seeds stays isolated from the store, so the option letters can change.
- BR-011: a credential sink seam for D2 dissectors (ADR-0022).
- C-005: no blocking write of the access log from the event loop.

## Behaviour

### Password hashing and secrets

1. THE `sha256` module MUST produce the digests of the NIST FIPS 180-4 example vectors (empty string, `abc`, the 448-bit and 896-bit messages, one million `a`), whether the input is given in one call or split at any byte boundary (NFR-011, ADR-0007).
2. WHEN the proxy starts THE `secret` module MUST read a 32-byte seed from `/dev/urandom` exactly once, before the event loop starts, and MUST make startup fail with a message on stderr when the read fails or is short after retries on `EINTR` (NFR-011).
3. WHEN a password is set (add, change, seed) THE user store MUST store a fresh 16-byte salt and `SHA-256(salt ‖ password)`, never the password itself; two users with the same password MUST get different stored digests (NFR-011, ADR-0007).
4. THE user store MUST compare digests in time independent of where they differ, and MUST run one hash and one comparison against a dummy entry when the username does not exist, so the reply time does not reveal whether a user exists (NFR-011).
5. THE user store MUST overwrite every temporary copy of a plaintext password it makes, and functions in `access/` MUST NOT write a password or digest to any log, record or output buffer (NFR-011, FR-042).

### User store

6. THE user store MUST accept a username only when it is 1–255 bytes, each in `0x21`–`0x7E`, none equal to `:`; otherwise the operation MUST fail with `USERS_INVALID` and change nothing (NFR-013, s5mp-v1 §2).
7. THE user store MUST accept a stored password only when it is 1–255 bytes without CR, LF or NUL; otherwise `USERS_INVALID` (NFR-013, s5mp-v1 §2).
8. WHEN a user is added with a name already present (byte-exact, case-sensitive) THE store MUST answer `USERS_EXISTS`; WHEN the store holds its configured capacity THE store MUST answer `USERS_LIMIT` (FR-030).
9. WHEN a delete or a demotion to `user` targets the only admin THE store MUST answer `USERS_DENIED` and change nothing; WHEN a delete targets the acting admin THE store MUST answer `USERS_DENIED` (FR-033).
10. WHEN an operation names a user that does not exist THE store MUST answer `USERS_NOTFOUND` (FR-030).
11. WHEN authentication is given a known username and its password THE store MUST return the user and its role; for any other input, including empty or over-long fields and bytes the validation rules forbid, it MUST fail without distinguishing the cause (FR-002, FR-010, FR-052).
12. THE store MUST list users sorted by username in byte order, each with role, open SOCKS session count, bytes client→destination, bytes destination→client and sessions total, and MUST never expose salt, digest or password (FR-030, FR-021, s5mp-v1 §4–5).
13. WHEN a SOCKS or management session authenticates THE store MUST attach it to the user's session index in O(1), and WHEN the session ends it MUST detach in O(1); detaching an already detached session MUST be a no-op (FR-032, NFR-017).
14. WHEN a user is deleted THE store MUST call each attached session's revoke callback exactly once, after unlinking it, and report the number revoked. WHEN `keep-sessions-on-delete` is on, SOCKS sessions MUST instead be unlinked without revocation and stop being attributed to any user; management sessions of the deleted user MUST be revoked in both cases (FR-032, NFR-011).
15. WHEN an admin is demoted to `user` THE store MUST revoke that user's attached management sessions and keep their SOCKS sessions (FR-033, NFR-011).
16. WHEN relayed bytes are reported for an attached session THE store MUST add them to that user's counters; a session detached by a kept delete MUST NOT affect any user, including one later re-added with the same name (FR-021).

### Settings

17. THE settings module MUST define exactly the twelve settings of s5mp-v1 §6, with the same names, types, defaults and ranges, and setting names MUST match case-insensitively (FR-031, NFR-008, NFR-009, NFR-024).
18. WHEN a value is set THE settings module MUST validate the whole value before changing anything: booleans exactly `on` or `off`; integers as 1–10 decimal digits with no sign, no leading zero and no whitespace, within the range; `log-level` exactly one of `error`, `warn`, `info`, `debug`. Any other value MUST answer `SETTINGS_INVALID` and leave the old value; an unknown name MUST answer `SETTINGS_UNKNOWN` (FR-031, NFR-013).
19. THE settings module MUST render every value in the same canonical form it accepts, so `GET` after `SET` returns the value as set (FR-031, s5mp-v1 §4).
20. Consumers MUST read a setting at the moment of use (pull model, ADR-0017); the settings module MUST NOT cache or push values, except that setting `log-level` MUST change the operational log level before `settings_set` returns (NFR-021).
21. WHEN `no-auth` is turned on while the SOCKS listener is bound to a non-loopback address THE settings module MUST log a warning (ADR-0008).

### Metrics

22. THE metrics module MUST expose exactly the metric names of s5mp-v1 §5, in that order, as unsigned decimal values, with `reply_00` … `reply_08` as nine separate names (FR-020, FR-021).
23. WHEN `sessions_current` rises above `sessions_peak` THE metrics module MUST raise `sessions_peak` to it; counters MUST never decrease; gauges MUST never go below zero (FR-021).
24. `resolve_latency_ms_avg` MUST be the integer mean over all recorded resolutions and 0 before the first; `resolve_latency_ms_max` the largest recorded; `uptime_seconds` MUST come from a monotonic clock (FR-021).
25. A reply code outside `0x00`–`0x08` passed to the metrics module MUST NOT write outside the counter array and MUST NOT change any counter (NFR-013).
26. All metrics, users and settings MUST start from their defaults or seeds on every start; `access/` MUST NOT open any file other than `/dev/urandom` (FR-022, FR-034, ADR-0009).

### Access log

27. THE record formatter MUST produce one line ending in LF with the nine ADR-0010 fields in order, separated by single spaces: ISO 8601 UTC timestamp `YYYY-MM-DDThh:mm:ssZ` of the session start, username or `-`, client address, destination as requested, address connected or `-`, outcome, bytes client→destination, bytes destination→client, duration in seconds with three decimals (FR-041, ADR-0010).
28. Addresses MUST be written as `a.b.c.d:port` for IPv4 and `[addr]:port` for IPv6, using the shared address formatter (FR-041).
29. The outcome field MUST be `0x00`–`0x08` for a session that sent a **reply**, `-` for a session that reached the request but ended without a reply (revoked, shut down), and `auth-fail` for a failed-authentication record (FR-040, FR-042).
30. WHEN a username or requested domain name contains a byte outside `0x21`–`0x7E` THE formatter MUST write that byte as `\xHH`, and an empty field as `-`, so no field can contain a space, CR or LF (NFR-013, FR-042).
31. A record MUST NOT exceed `ACCESSLOG_LINE_MAX` (1024) bytes. An escaped username or domain longer than 255 bytes MUST be cut at an escape boundary to at most 253 bytes and end in `..` (NFR-003).
32. WHEN a record is appended THE access log MUST store it in a ring of fixed capacity without any I/O; WHEN the ring has no free slot for undrained records THE log MUST drop the oldest undrained record and increment `log_dropped` (ADR-0010, C-005).
33. THE access log MUST write to its descriptor only from the selector's write callback, at most one bounded chunk per callback, MUST subscribe to write interest only while data is pending, MUST resume a partial write at the next unwritten byte, and MUST treat `EAGAIN`, `EWOULDBLOCK` and `EINTR` as "try again later" (NFR-007, C-005, ADR-0010).
34. WHEN a write to the log descriptor fails with any other error THE access log MUST log one error, stop draining, unregister the descriptor and keep accepting and serving records for queries (ADR-0010, NFR-017).
35. THE access log MUST answer a query for the last `n` records, oldest first, with `n` capped by what the ring still holds; a record already drained to the descriptor MUST still be queryable until overwritten (FR-043).
36. THE access log MUST report whether undrained data remains, so shutdown can flush before exit, and MUST restore the descriptor's original file status flags when detached (FR-012).

### Seeding and the D2 seam

37. THE seeder MUST turn each user seed `name:password` into a user of the given role, splitting at the first `:`, validating both parts with criteria 6–7, and MUST reject a missing `:`, a duplicate name or more seeds than the store holds with an error naming the offending username or position, never the password (FR-034, NFR-013, ADR-0007).
38. THE seeder SHOULD overwrite the password bytes of each seed string after hashing, so the password no longer appears in the process's argument memory (NFR-011).
39. WHEN seeding ends with no users and `no-auth` off THE seeder MUST log a warning that every session will be rejected; WHEN it ends with no admin it MUST log a warning that the management protocol cannot be used (ADR-0008, ADR-0007).
40. THE seeder MUST take its input as a plain structure (user seeds with roles, dissectors flag), so only the option parser knows option letters (BR-010).
41. `access/credlog.h` MUST define the credential record and the `struct credential_sink` interface that ADR-0022's `feed` receives, with no implementation in D1 (BR-011, FR-060).

## Edge cases

| Input or state | Covered by |
|---|---|
| Username of 0 or 256 bytes; containing `0x20`, `0x7F`, `0x80`, `:` or NUL | 6, users test `invalid_names` |
| Username of exactly 255 bytes; `!` and `~` (range ends) | 6, users test `boundary_names` |
| Password containing CR, LF or NUL; 0 or 256 bytes; containing `:` and spaces | 7, users test `passwords` |
| `alice` and `Alice` added together | 8, users test `case_sensitive` |
| Store at capacity, then a delete, then an add | 8, users test `capacity` |
| Only admin deletes themselves; only admin demoted; two admins, one demotes themselves | 9, 15, users test `admin_invariants` |
| Authentication with unknown user, wrong password, empty password, 255-byte inputs | 4, 11, users test `authenticate` |
| Delete a user with three SOCKS and one management session, with keep off and on | 14, users test `revoke` |
| Revoke callback detaches its own session again | 13, 14, users test `revoke_reentrant_detach` |
| Delete with keep on, re-add the same name, old session reports bytes | 16, users test `kept_session_unattributed` |
| Role change to the current role | users test `role_noop` (answers `USERS_OK`) |
| `SET MAX-CLIENTS 10`; `SET no-auth On`; values `0`, `65536`, `-1`, `+5`, `05`, ` 5`, empty, `99999999999` | 17, 18, settings test `parse` |
| `GET` of every setting right after start | 17, 19, settings test `defaults` |
| Reply code `0x09` or `0xFF` to the metrics module | 25, metrics test `reply_bounds` |
| No resolutions yet | 24, metrics test `resolve_empty` |
| Session closes twice through a bug in the caller | 23, metrics test `gauge_floor` |
| IPv6 client, IPv4-mapped connected address, domain destination, IPv6 literal destination | 27, 28, accesslog test `format_addresses` |
| Failed authentication with an empty username, with `bad\r\nname` | 29, 30, accesslog test `format_auth_fail` |
| 255-byte domain made entirely of `0xFF` bytes | 30, 31, accesslog test `format_truncate` |
| Ring full with the drain stalled; ring full while a chunk is half written | 32, accesslog test `drop_oldest` |
| Peer reads one byte at a time through a socketpair with a small `SO_SNDBUF` | 33, accesslog test `partial_drain` |
| Peer closes the reading end (`EPIPE`) | 34, accesslog test `sink_error` |
| `LOG 1000` with 3 records; query after the ring wrapped | 35, accesslog test `query` |
| Seed `alice` (no `:`), `:pw`, `alice:`, `alice:a:b`, the same name twice, the same name as user and admin | 37, seed test `specs` |
| Start with no seeds; start with only `user` seeds | 39, seed test `warnings` |
| `/dev/urandom` unreadable, or shorter than 32 bytes | 2, secret test `init_failure` (through `secret_init_from` with a missing path and a short regular file) |

## Out of scope

- Management commands, reply formatting, dot-stuffing and the `LOGIN` failure limit and delay (NFR-014): 0005. The failure limit is not an S5MP §6 setting, so 0005 owns its constant.
- Call sites in sessions (authenticate, attach, report bytes, append records, update metrics): 0003 and 0005.
- Option letters and `getopt` parsing: the server option parser in 0003, on `common/cli` from 0002. The baseline proposal for the first admin is in design.md and waits on BR-010.
- Credential record storage and `CREDS`: D2 (FR-060–FR-062).
- Persisting users or settings and a configuration file: `docs/extensions.md` (ADR-0009).
- Key stretching (many hash rounds) for stored passwords: it would cost event-loop time on every authentication; ADR-0007 settles on one salted SHA-256, and the report lists the limitation.
- Choosing the access-log destination: D1 always uses stdout (ADR-0010).
