# SOCKS5 session

Tracking issue: TBD

## Problem

Nothing in the repository serves SOCKS clients yet. The course material only offers a partial `socks5nio.c` whose handlers close the session on `EAGAIN`, drop the `0xFF` reply, block on errors and leak on cleanup, and an IPv4-only `main.c` with an unsafe signal flag and a 20-connection backlog (course-module audit). This spec builds the proxy's own behaviour on top of the event-loop core (0002) and the shared state in `access/` (0004): byte-stream parsers for the three **handshake** messages, the session state machine with its deadlines and lingering close, the connector with sequential **connection attempts** and the loopback deny, the **relay** with half-close, backpressure and the dissector read tap, and the server `main` that opens the listeners, handles signals and protects the process from descriptor exhaustion. Real **SOCKS clients** (curl, Chromium, Firefox, proxychains-ng, PySocks) and every edge case of the SOCKS5 research must work or fail with the precise reply.

## Requirements covered

- FR-001: at least 500 concurrent **sessions**, target 1000.
- FR-002: RFC 1929 username/password **authentication**.
- FR-003, FR-004, FR-005: `CONNECT` to IPv4, IPv6 and domain-name **destinations**.
- FR-006: one **connection attempt** per resolved address, sequential, in resolver order (ADR-0018).
- FR-007: the most specific reply code for every failure, with the team mapping.
- FR-008: `BIND` and `UDP ASSOCIATE` answered with `0x07`.
- FR-009: method selection by server preference (ADR-0008).
- FR-010: RFC 1929 failures, empty fields, `VER 0x01`.
- FR-011: malformed messages per phase; parsers are byte streams.
- FR-012: graceful shutdown on `SIGINT`/`SIGTERM`.
- FR-013: loopback and own-listener destinations denied (ADR-0019).
- FR-014: early data kept and forwarded after success, discarded on failure.
- FR-015: complete replies delivered before close; lingering close; success `BND` from the **destination side**.
- FR-016: destination validation and IP literals inside ATYP `0x03`.
- FR-020, FR-021: call sites that feed the **metrics** (the counters live in 0004).
- FR-032: sessions of a deleted **user** are closed (session side of the revoke callback).
- FR-040, FR-041, FR-042: call sites that emit **access records** (format and sink in 0004).
- FR-050: the **management protocol** listeners are opened by `main` (the protocol is 0005).
- FR-061, BR-011: the `-N` switch and the dissector seam with an empty registry (ADR-0022).
- NFR-001, NFR-002, NFR-003, NFR-006, NFR-007: single event loop, no descriptor ceiling, fixed buffers, no head-of-line blocking, partial transfers and backpressure.
- NFR-008, NFR-009, NFR-010, NFR-012, NFR-024: timeouts, max-clients and `RLIMIT_NOFILE`, `EMFILE` backpressure, full resolver queue, buffer size.
- NFR-011, NFR-013, NFR-015: security baseline at the SOCKS boundary, validated input, no state shared with **management sessions**.
- NFR-016, NFR-017: sanitizer-clean, every resource released exactly once.
- NFR-019, NFR-020, NFR-021, BR-010: POSIX option parsing isolated in one module, leveled operational log on stderr.
- C-001, C-004, C-005, C-007: C11/POSIX, attribution of derived code, non-blocking I/O through the selector, course material untouched.

## Behaviour

Unless a criterion says otherwise, "the session" is `src/server/socks5/session.c`, "close" means release both descriptors through the selector, and "lingering close" is criterion 34.

### Method negotiation

1. WHEN a complete method negotiation message offers `0x02` THE session MUST answer `05 02`, whatever the order of the offered methods and whatever the `no-auth` **setting** (FR-009, ADR-0008).
2. WHEN the offered methods do not include `0x02` but include `0x00` and `no-auth` is on THE session MUST answer `05 00` and go directly to the **request** (FR-009).
3. WHEN no offered method is acceptable, including `NMETHODS = 0` and `0x00` alone with `no-auth` off, THE session MUST answer `05 FF` and then do a lingering close (FR-009, FR-015).
4. WHEN the first byte of the method negotiation message is not `0x05`, or the **SOCKS client** sends EOF after at least one byte and before the message is complete, THE session MUST answer `05 FF` and do a lingering close (FR-011, FR-015).
5. WHEN the **SOCKS client** closes or resets before sending any byte THE session MUST close without writing anything (FR-011, NFR-017).

### Authentication (RFC 1929)

6. WHEN `0x02` was selected and a complete sub-negotiation carries a username and password that the **user store** accepts THE session MUST answer `01 00`, attach itself to that **user** in the user store, increment `auth_success`, and continue with the request (FR-002, FR-010, FR-021, FR-032).
7. WHEN the credentials are rejected for any reason, including an unknown user, a wrong password, `ULEN = 0` or `PLEN = 0`, THE session MUST answer `01 01` at once (never `01 00` followed by a later failure), append a failed-authentication access record without the password, increment `auth_failure`, and do a lingering close (FR-010, FR-042, FR-021, FR-015).
8. WHEN the sub-negotiation `VER` byte is not `0x01`, or the client sends EOF before the sub-negotiation is complete, THE session MUST close without an answer (FR-010, FR-011).
9. THE session MUST write `0x01` as the `VER` byte of every sub-negotiation answer (FR-010).
10. THE session MUST overwrite the received password bytes as soon as the user store returns, and no log line, access record or **metric** MUST contain them (NFR-011).

### Request parsing and validation

11. WHEN a complete request is `CONNECT` with ATYP `0x01` THE session MUST make exactly one connection attempt to that IPv4 address and port (FR-003, ADR-0018).
12. WHEN a complete request is `CONNECT` with ATYP `0x04` THE session MUST make exactly one connection attempt to that IPv6 address and port, converting an IPv4-mapped address (`::ffff:a.b.c.d`) to IPv4 first (FR-004, ADR-0018).
13. WHEN a complete request is `CONNECT` with ATYP `0x03` and the name is not an IP literal THE session MUST submit the name to the resolver pool and attempt the resolved addresses in resolver order (FR-005, FR-006, ADR-0004).
14. WHEN an ATYP `0x03` name parses with `inet_pton` as an IPv4 or IPv6 literal THE session MUST NOT use the resolver and MUST make exactly one connection attempt to that address, as for criteria 11 and 12 (FR-016, ADR-0018).
15. WHEN a complete request has `CMD` `0x02` (`BIND`), `0x03` (`UDP ASSOCIATE`) or any value other than `0x01` THE session MUST answer reply `0x07` and do a lingering close, without validating or connecting to the destination (FR-008, FR-007).
16. WHEN the ATYP byte is not `0x01`, `0x03` or `0x04` THE session MUST stop parsing at that byte and answer reply `0x08` with a lingering close (FR-007).
17. WHEN the request `VER` is not `0x05`, `RSV` is not `0x00`, or the client sends EOF before the request is complete THE session MUST answer reply `0x01` and do a lingering close (FR-011).
18. WHEN the destination is an empty name, the name `.`, a name containing a byte ≤ `0x20`, `0x7F` or ≥ `0x80` (NUL included), port 0, or the unspecified address (`0.0.0.0`, `::`, `::ffff:0.0.0.0`, also as a literal in ATYP `0x03`) THE session MUST answer reply `0x01` without resolving or connecting (FR-016, NFR-013).
19. WHEN a valid name ends in `.` THE session MUST pass it to the resolver unchanged and MUST report it in the access record exactly as received (FR-005, FR-041).

### Destination policy

20. WHILE `allow-loopback` is off, WHEN the address of an attempt is in `127.0.0.0/8`, `::1` or `::ffff:127.0.0.0/104`, or equals the address and port of one of the proxy's own non-wildcard listeners, THE connector MUST NOT connect to it (FR-013, ADR-0019).
21. WHEN every candidate address of a request is excluded by criterion 20 or is unspecified THE session MUST answer reply `0x02` if at least one was excluded by criterion 20, and `0x01` otherwise; excluded addresses MUST NOT count as connection attempts (FR-013, FR-007, FR-016).
22. WHILE `allow-loopback` is off, WHEN an attempt connects and the destination socket's local address equals its peer address and the peer port is one of the proxy's listening ports THE connector MUST close that socket and treat the address as excluded by criterion 20 (FR-013, ADR-0019).
23. THE connector MUST read `allow-loopback` at each attempt, and the unspecified addresses MUST stay rejected when it is on (FR-013, FR-016, ADR-0017).

### Name resolution and connection attempts

24. WHEN the resolver queue is full THE session MUST answer reply `0x01` (NFR-012).
25. WHEN resolution fails, returns no address, or does not complete within `resolve-timeout` THE session MUST answer reply `0x04`, and on the timeout MUST cancel the resolver job (FR-007, NFR-008, ADR-0004).
26. THE connector MUST make attempts one at a time, never overlapping, each with a non-blocking `connect`, write interest on the attempt socket and a deadline of `connect-timeout`; WHEN an attempt fails or times out it MUST close that socket and start the next candidate (FR-006, NFR-008, C-005, ADR-0018).
27. WHEN `connect` returns 0 at once THE connector MUST treat the attempt as connected; WHEN it returns `EINPROGRESS` the outcome MUST be read from `SO_ERROR` once the socket is writable (C-005, NFR-001).
28. WHEN every attempt failed THE session MUST answer `0x05` if any attempt was refused, and otherwise the code of the last failure (FR-006, ADR-0018).
29. THE session MUST map failures to reply codes exactly as FR-007 lists them: `ENETUNREACH` → `0x03`; `EHOSTUNREACH` or a resolution failure → `0x04`; `ECONNREFUSED` → `0x05`; `ETIMEDOUT` or the attempt deadline → `0x06`; anything else, including `EAFNOSUPPORT` and `socket()` failing, → `0x01` (FR-007).
30. THE session MUST increment `connect_attempts` once per attempt, `connect_fallbacks` once per request that needed more than one attempt, and record `resolve_total`, `resolve_failures` and the resolution latency (FR-021).

### Replies, early data and close

31. THE session MUST write every failure reply as the 10 bytes `05 REP 00 01 00 00 00 00 00 00` (FR-015, FR-007).
32. WHEN an attempt connects THE session MUST answer `05 00 00` followed by the `getsockname()` address of the **destination side**: ATYP `0x01` for IPv4 and IPv4-mapped addresses, ATYP `0x04` for IPv6 (FR-015).
33. THE session MUST increment `reply_XX` for each reply code it writes, and only for replies that were queued in full (FR-021).
34. WHEN the session must close after queuing a reply (criteria 3, 4, 7, 15–18, 21, 24, 25, 28) THE session MUST flush the reply through the selector, accepting partial writes, then `shutdown(SHUT_WR)`, then read and discard client input until EOF or an error, then close, and the whole sequence MUST end within 10 s of the failure being detected (FR-015, NFR-008).
35. WHEN the client sent bytes after the request, in the same reads as the handshake, THE session MUST keep them, forward them to the destination before any later client byte after a success reply, and discard them on failure (FR-014, NFR-003).
36. WHEN bytes of a later handshake message arrive together with an earlier one THE session MUST process them after the earlier answer is flushed, without waiting for new readiness, so a pipelined client is served exactly like a lock-step one (FR-011, NFR-003).

### Relay

37. WHILE relaying THE session MUST copy bytes in both directions, unmodified and in order (FR-003, FR-004, FR-005, NFR-007).
38. WHEN a write accepts fewer bytes than offered THE relay MUST keep the rest buffered and resume from the first unwritten byte, so no byte is lost or sent twice (NFR-007).
39. WHILE the buffer toward one side is full THE relay MUST NOT read from the other side, and MUST resume reading as soon as room is freed; each session MUST use exactly two buffers of `io-buffer-size` bytes, read when the session is accepted (NFR-007, NFR-003, NFR-024).
40. WHEN one side sends EOF THE relay MUST forward it as `shutdown(SHUT_WR)` to the other side once the buffer toward it has drained, MUST keep relaying the other direction, and MUST end the session when both directions are closed (ADR-0021, NFR-007).
41. WHEN a read or write on either side fails with an error other than `EAGAIN`, `EWOULDBLOCK` or `EINTR` THE relay MUST end the session (NFR-017).
42. WHEN no byte moves in either direction for `idle-timeout` THE session MUST close (NFR-008).
43. WHEN the `dissectors` setting is on as the session enters `RELAY` and a registered dissector matches the destination THE relay MUST pass every byte it reads to that dissector's `feed` exactly once, in order, tagged with its direction, before writing it; WHEN the setting is off or nothing matches THE relay MUST call no dissector. The D1 registry MUST be empty (ADR-0022, BR-011, FR-061).

### State machine, deadlines and resources

44. THE session MUST close without a reply WHEN the handshake (from accept up to a complete request) exceeds `handshake-timeout`; WHEN it enters `REPLY_WRITE` it MUST get a fresh `handshake-timeout` window for flushing the success reply (NFR-008, ADR-0021).
45. THE session MUST read each setting at the moment of use: `io-buffer-size`, `handshake-timeout` and `max-clients` at accept, `no-auth` at method selection, `resolve-timeout` at submission, `connect-timeout` and `allow-loopback` at each attempt, `idle-timeout` at each idle check, `dissectors` on entering `RELAY` (FR-031, ADR-0017).
46. WHEN a read, write, `accept` or `connect` returns `EAGAIN`, `EWOULDBLOCK` or `EINTR`, or a handler runs on a spurious readiness, THE session MUST wait for the next readiness and MUST NOT close (NFR-007, C-005).
47. WHEN a session leaves `RESOLVING` or `CONNECTING` for any reason other than their normal outcome (deadline, revocation, shutdown, or a client failure found when the reply is written) THE session MUST cancel the resolver job or close the attempt socket, and no later resolver completion MUST reach the freed session (NFR-017, ADR-0004).
48. THE session MUST release the client descriptor, the destination descriptor, both buffers, the resolver job and the resolved address list exactly once on every path, including revocation and shutdown (NFR-017, NFR-016).
49. WHEN a session that reached the request ends THE session MUST append exactly one access record with: start time, username or none, client address, destination as requested, address connected or none, the reply code sent or none, bytes client→destination, bytes destination→client, and duration (FR-040, FR-041).
50. THE session MUST update `sessions_total`, `sessions_current` and `sessions_peak` at accept and close, the byte counters per direction on every relayed write, `fds_in_use` for every descriptor it opens and closes, and the per-user counters through the user store (FR-020, FR-021).
51. WHEN the user store revokes an authenticated session (FR-032) THE session MUST close at once, without a reply or lingering close, and still write its access record if it reached the request (FR-032, FR-040, ADR-0021).
52. THE session MUST never call a blocking function and MUST do bounded work per readiness event (at most one `recv` and one `send` per descriptor), so a slow, idle or malicious peer cannot delay any other session or management session (NFR-006, NFR-001, C-005).

### Server process

53. WHEN started without `-l` THE proxy MUST listen for SOCKS on `0.0.0.0:1080` and `[::]:1080` (`IPV6_V6ONLY` on); WHEN `-l` is given it MUST open exactly that numeric IPv4 or IPv6 address, with `IPV6_V6ONLY` off for `::`; every SOCKS listener MUST be non-blocking and close-on-exec, with `SO_REUSEADDR` and a backlog of `SOMAXCONN`. THE proxy MUST open the management listener the same way on the `-L`/`-P` address (default `127.0.0.1:8080`, IPv4 or IPv6) and hand it to `mgmt_server_new` (0005) (FR-001, FR-050, NFR-011, BR-010).
54. WHEN a default IPv6 listener cannot be opened because IPv6 is unavailable (`EAFNOSUPPORT`, `EADDRNOTAVAIL`) THE proxy MUST log a warning and continue; WHEN any other listener cannot be opened, or an option is invalid, THE proxy MUST print the reason on stderr and exit with status 1 (NFR-019, NFR-021).
55. WHEN a SOCKS connection arrives while `sessions_current` ≥ `max-clients` THE proxy MUST accept and close it at once and increment `sessions_rejected_max_clients` (NFR-009).
56. AT startup THE proxy MUST raise the soft `RLIMIT_NOFILE` to cover `2 × max-clients + 64` descriptors, capped by the hard limit, and MUST log a warning naming both numbers when it cannot (NFR-009, NFR-002).
57. WHEN `accept` fails with `EMFILE`, `ENFILE`, `ENOBUFS` or `ENOMEM` THE proxy MUST stop accepting on every SOCKS listener until a session releases its descriptors or 1 s has passed, log one warning per pause, and never spin (NFR-010).
58. WHEN `accept` fails with `ECONNABORTED`, `EINTR`, `EAGAIN` or `EWOULDBLOCK` THE proxy MUST continue, and it MUST accept at most 64 connections per listener readiness event (NFR-006, NFR-007).
59. WHEN the proxy receives `SIGINT` or `SIGTERM` THE proxy MUST stop accepting, close every session and management session, run the event loop until the access log is drained or 2 s have passed, release every resource and exit with status 0; a second signal MUST skip the drain (FR-012, NFR-016).
60. THE proxy MUST ignore `SIGPIPE` and MUST install `SIGINT`/`SIGTERM` handlers with `sigaction` that only set a `volatile sig_atomic_t` counter and call `selector_wake`; the shutdown itself MUST run on the loop thread (FR-012, C-005).
61. THE proxy MUST log operational events to stderr through `common/log`, never to stdout, which carries the access log; WHEN the management listener is bound to a non-loopback address THE proxy MUST log a `warn` line saying the management protocol is plaintext (NFR-021, NFR-011, ADR-0007, ADR-0010).
62. THE option parser MUST accept the course `args.c` set (`-h -l -L -N -p -P -u -v`) plus `-a name:pass` for an admin seed (0004 baseline) with POSIX `getopt`; it MUST reject ports outside 1–65535, non-numeric addresses, unknown options and missing arguments without exiting from inside the parser; `-h` and `-v` (`PROJECT_VERSION`, 0005) MUST print to stdout and exit with status 0; it MUST be the only module that knows option letters. `-u`/`-a` values are validated by the 0004 seeder (BR-010, NFR-013, NFR-019, NFR-020, FR-061).


## Edge cases

Every row of the research edge-case table and every research recommendation (`docs/research/socks5-edge-cases.md` on `origin/research/socks5-edge-cases`) maps to a criterion and a test. Unit tests are `check` binaries in `tests/server/` (written `file` `case`). Conformance tests are pytest cases in `tools/conformance/`, in the module names of 0001's coverage matrix, run against a real proxy; handshake cases are parametrised over 0001's four chunking modes (`WHOLE`, `BYTE`, `RANDOM`, `PIPELINED`) unless the row says otherwise. Cases that need a non-default setting use 0001's `proxy_with`/`fresh_proxy` fixtures, which apply settings through S5MP `SET`.

### Research edge-case table

| Row | Our behaviour | Criterion | Test |
|---|---|---|---|
| `NMETHODS = 0` | `05 FF`, lingering close | 3 | `hello_test` `nmethods_zero`; `test_negotiation.py::test_nmethods_zero` |
| Method preference | Server order: `02`, then `00` if `no-auth`, else `FF` | 1, 2, 3 | `hello_test` `select_matrix`; `test_negotiation.py::test_method_choice` |
| Pipelined messages in one segment | Each parser consumes one message; the remainder feeds the next | 36 | `session_test` `pipelined_handshake`; `test_negotiation.py::test_pipelined` (hello, auth, request and data in one `send`) |
| Domain length 0 | `0x01` | 18 | `dest_test` `empty_name`; `test_request.py::test_invalid_dest[empty]` |
| Trailing dot | Passed unchanged, recorded as received | 19 | `dest_test` `trailing_dot`; `test_request.py::test_trailing_dot` (record read from stdout) |
| Non-ASCII, NUL, control bytes in the name | `0x01` before the resolver | 18 | `dest_test` `name_bytes` (all 256 values at first, middle and last position); `test_request.py::test_invalid_dest[nul,space,del,0x80,0xff]` |
| Port 0 | `0x01` for every ATYP | 18 | `dest_test` `port_zero`; `test_request.py::test_invalid_dest[port0-*]` |
| `0.0.0.0` / `::` as destination | `0x01`, also `::ffff:0.0.0.0` and the same values as ATYP `03` literals | 18, 23 | `dest_test` `unspecified`; `test_request.py::test_invalid_dest[unspec-*]`, also with `allow-loopback on` |
| `RSV ≠ 0` in the request | `0x01` | 17 | `request_test` `rsv_nonzero`; `test_request.py::test_rsv` |
| Bytes after the request | Kept, forwarded first after success, dropped on failure | 35 | `session_test` `early_data`; `test_early_data.py::test_forwarded`, `::test_dropped_on_failure` (the `Sink` mock receives nothing) |
| Reply `BND`, success | `getsockname()` of the destination side, ATYP `01` or `04` | 32 | `request_test` `marshal_success`; `test_replies.py::test_bnd_v4`, `::test_bnd_v6` |
| Reply `BND`, failure | `01 0.0.0.0:0`, 10 bytes | 31 | `request_test` `marshal_failure`; `test_replies.py::test_failure_length` for every reply code the proxy can produce |
| Errno → reply code | FR-007 mapping | 29 | `connector_test` `errno_map` (table over every listed errno and three others); `test_replies.py::test_refused`, `::test_unresolvable`, `::test_timeout` |
| RFC 1929 `VER ≠ 01` | Close without an answer | 8 | `auth_test` `bad_version`; `test_auth.py::test_bad_version` |
| `ULEN = 0` or `PLEN = 0` | Well framed; `01 01`, failed-auth record | 7 | `auth_test` `empty_fields`; `test_auth.py::test_empty_user`, `::test_empty_password` |
| Sub-negotiation result timing | Real result at once | 7 | `test_auth.py::test_bad_password_immediate` (`01 01` arrives without sending a request) |
| Close after an error reply | Lingering close within 10 s | 34 | `session_test` `linger`; `test_close.py::test_reply_survives_unread_input`, `::test_linger_cap` |
| RFC 1122 RST when closing with unread data | Avoided by the lingering close | 34 | `test_close.py::test_reply_survives_unread_input` (client sends 4 KiB of junk after the request, then reads: full reply, then FIN, no RST) |

### Research recommendations

| # | Our behaviour | Criterion | Test |
|---|---|---|---|
| 1 | Byte-stream parsers, remainder kept | 36, NFR-003 | `hello_test`, `auth_test`, `request_test` `splits`: every valid message fed whole, byte by byte and in 1000 seeded random splits gives the same result and leaves trailing bytes unread; `test_negotiation.py::test_pipelined` |
| 2 | Server preference; `NMETHODS = 0` → `FF`; Chromium demo note | 1–3 | `hello_test` `select_matrix`; the note goes into the report's test examples (0007) |
| 3 | Per-phase malformed handling | 4, 8, 17 | `test_negotiation.py::test_bad_version`, `test_auth.py::test_bad_version`, `test_request.py::test_bad_version` |
| 4 | Answer with `VER 01`, accept only `VER 01` | 8, 9 | `auth_test` `marshal`; `test_auth.py::test_reply_version` |
| 5 | Empty fields are failed logins, answered at once and recorded | 7 | `test_auth.py::test_empty_password` (record checked on stdout; 0004 owns the format) |
| 6 | Names validated before the resolver; ≥ `0x80` rejected; trailing dot kept | 18, 19 | rows above |
| 7 | IP literals inside ATYP `03` skip the resolver | 14 | `dest_test` `literal_in_name`; `test_request.py::test_literal_in_name` (`resolve_total` unchanged in `METRICS`) |
| 8 | Port 0 and unspecified addresses → `0x01` | 18 | rows above |
| 9 | Loopback denied by default with `0x02`, behind `allow-loopback` | 20–23 | `dest_test` `loopback`; `test_replies.py::test_loopback_denied` (`127.0.0.1`, `127.1.2.3`, `::1`, `::ffff:127.0.0.1`, `localhost`, the management port) with `allow-loopback off`, `::test_loopback_allowed` with it on |
| 10 | Complete replies, `RSV 00`, IPv4-mapped `BND` as ATYP `01` | 31, 32 | `request_test` `marshal_mapped`; `test_replies.py` |
| 11 | Mapping kept; `0x08` only for an unknown ATYP; `0x06` for timeouts | 16, 29 | `test_replies.py::test_unknown_atyp`, `::test_timeout` |
| 12 | Non-blocking flush, `SHUT_WR`, drain, close, 10 s cap | 34 | `session_test` `linger_partial_write` (minimum `SO_SNDBUF`); `test_close.py` |
| 13 | Early data held in the fixed buffer | 35 | rows above |
| 14 | Several addresses only for ATYP `03` | 11–14, 26 | `connector_test` `single_attempt_for_address` |
| 15 | `RSV ≠ 00` → `0x01` | 17 | rows above |
| 16 | Every row in `tools/conformance/`; curl `socks5h://`; Firefox with remote DNS; Chromium with `no-auth` on | all | this table; curl e2e (0001/T5); the manual browser checklist of T11 |

### Client behaviour from the survey

| Client behaviour | Criterion | Test |
|---|---|---|
| Chromium, and Firefox or curl without credentials, offer only `00`; with `no-auth` off they get `05 FF` | 3 | `test_negotiation.py::test_only_noauth_offered` |
| curl and proxychains offer `00` before `02`; `02` is chosen even with `no-auth` on | 1 | `test_negotiation.py::test_method_choice[00-02-noauth-on]` |
| curl reads the whole reply before `REP` | 31 | `test_replies.py::test_failure_length` |
| Chromium rejects a reply with `RSV ≠ 00` | 31, 32 | `test_replies.py::test_rsv_zero` |
| Firefox and PySocks require `VER 01` in the sub-negotiation answer | 9 | `test_auth.py::test_reply_version` |
| Chromium sends every host, `127.0.0.1` and `::1` included, as ATYP `03` | 14, 20 | `test_replies.py::test_loopback_literal_in_name` |
| curl retries the other family on `0x08` | 16, 29 | `connector_test` `errno_map` (`EAFNOSUPPORT` → `0x01`, never `0x08`) |
| PySocks misframes lengths ≥ 128 | 7, 17, 34 | `auth_test`, `request_test` `random_bytes` (100 000 seeded random inputs: always done, error or needs-more, never a read past the message) |

### Other inputs and states

| Input or state | Criterion | Test |
|---|---|---|
| 513-byte sub-negotiation (255-byte user and password) with `io-buffer-size 512` | 6, 39 | `auth_test` `max_lengths`; `test_auth.py::test_max_lengths` |
| Every byte value at every parser position | 4, 8, 16, 17 | `hello_test`, `auth_test`, `request_test` `all_bytes` |
| `CMD 0x09` with a valid destination | 15 | `request_test` `unknown_cmd`; `test_replies.py::test_cmd[0x02,0x03,0x09]` |
| `CMD 0x02` with an unknown ATYP | 16 | `test_replies.py::test_cmd_and_atyp` (`0x08`: parsing stops at ATYP) |
| Name `127.1` (not an `inet_pton` literal; the resolver may return `127.0.0.1`) | 20, 21 | `test_replies.py::test_short_loopback_name` (`0x02` or `0x04`, never connected) |
| Name resolving to a loopback and a non-loopback address | 20, 21, 26 | `connector_test` `filter_then_attempt` |
| Three candidates: silent, refused, open | 26, 28, 30 | `connector_test` `sequential` (connects to the third, `connect_attempts` 3, `connect_fallbacks` 1); lab scenario with the mock DNS (0006) |
| Every candidate times out except one refused | 28 | `connector_test` `refused_wins` |
| IPv6 candidate on a host without IPv6 | 26, 29 | `connector_test` `immediate_failure_moves_on` |
| `socket()` fails during an attempt | 29, 48 | `connector_test` `socket_failure` (`0x01`, nothing leaked) |
| `connect` returns 0 at once | 27 | `connector_test` `immediate_connect` |
| Wildcard listener reached through the host's own non-loopback address | 22 | `connector_test` `self_connection` (skipped when the host has no non-loopback IPv4) |
| Session closes while resolving; the completion arrives later | 47, 48 | `session_test` `close_while_resolving` (stub lookup; ASan, valgrind and TSan clean) |
| Session closes while connecting | 47, 48 | `session_test` `close_while_connecting` |
| Client resets during `RESOLVING`; failure found when the reply is written | 47, 48 | `session_test` `reset_before_reply` |
| Resolution slower than `resolve-timeout` | 25 | `session_test` `resolve_timeout` |
| Resolver queue full | 24 | `session_test` `resolver_full` (queue capacity 1, worker blocked) |
| Client stops reading while the destination streams | 39 | `relay_test` `backpressure`; `test_relay.py::test_silent_destination` (other sessions on the same proxy unaffected) |
| Destination accepts a few bytes per write | 38 | `relay_test` `partial_writes` (minimum `SO_SNDBUF`, 1 MiB random payload, SHA-256 compared) |
| Read pointer near the end with free space at the front | 39 | `relay_test` `compaction` |
| Client half-closes, destination keeps sending | 40 | `relay_test` `half_close_c2d`; `test_relay.py::test_half_close` |
| Destination half-closes, client keeps sending | 40 | `relay_test` `half_close_d2c` |
| Both sides send EOF with data buffered both ways | 40, 48 | `relay_test` `both_eof_drains` |
| Reset from either side mid-stream | 41 | `relay_test` `reset`; `test_relay.py::test_destination_reset` |
| No traffic for `idle-timeout` | 42 | `session_test` `idle_timeout`; `test_timeouts.py::test_idle` with `idle-timeout 1` |
| Peer silent after accept | 44 | `test_timeouts.py::test_handshake` with `handshake-timeout 1` |
| Connect phase longer than `handshake-timeout` | 44 | `session_test` `reply_after_long_connect` |
| Client never reads during the lingering close | 34 | `test_close.py::test_linger_cap` (closed within 10 s) |
| Handler called on a spurious readiness | 46 | `session_test` `spurious_wakeup` |
| User deleted while the session is in each state after authentication | 51, 48 | `session_test` `revoke_each_state` |
| Dissector tap with a test dissector; `dissectors` off; empty registry | 43 | `relay_test` `tap_order` (each byte once, in order, per direction, under partial writes); `dissect_test` `empty_registry` |
| 1000 concurrent sessions, then one more | 55, FR-001 | stress smoke (0001/T6) and Test A (0006); `test_limits.py::test_max_clients` with `max-clients 2` |
| Descriptors exhausted | 57 | `test_limits.py::test_emfile` (proxy under `ulimit -n 64`: CPU time stays flat while paused, accepts resume once sessions close) |
| Hard `RLIMIT_NOFILE` below the need | 56 | `listen_test` `nofile_target` |
| IPv6 unavailable | 54 | `listen_test` `failure_fatal` (`EAFNOSUPPORT` and `EADDRNOTAVAIL` on the default `::` listener are not fatal; on `-l ::` they are) |
| SOCKS port already in use | 54 | `test_shutdown.py::test_port_in_use` (exit 1, reason on stderr) |
| `SIGTERM` with sessions in every state; a second signal during the drain | 59, 48 | `test_shutdown.py::test_sigterm_busy`, `::test_second_signal` (exit 0, valgrind clean in CI) |
| `-p 0`, `-p 65536`, `-l example.org`, `-x`, `-p` without a value, `-h`, `-v` | 62 | `options_test` |

## Out of scope

- `BIND` and `UDP ASSOCIATE` beyond the `0x07` refusal (ADR-0005, `docs/extensions.md`).
- Happy Eyeballs and parallel attempts (ADR-0018, `docs/extensions.md`).
- CIDR allow and deny lists beyond the loopback rule (ADR-0019, `docs/extensions.md`).
- GSS-API (method `0x01`) and IDN conversion; clients send punycode (research #5).
- Real dissectors and credential storage: D2 (FR-060, FR-062). D1 ships the interface, the empty registry and the relay hook.
- The user store, settings, metrics, the access-log ring and the record format: 0004. The management protocol, its sessions and their own `EMFILE` pause: 0005.
- The selector, `stm`, buffer, address formatting, `SIGPIPE` flags and the resolver pool: 0002.
- Final option letters: they wait on BR-010; criterion 62 keeps the course set plus `-a` until then.
- epoll or kqueue backends (ADR-0003, `docs/extensions.md`).
- Detecting a client that disappears during `RESOLVING` or `CONNECTING` before the reply is written: ADR-0021 gives those states no client interest; see design.md, Decisions.
