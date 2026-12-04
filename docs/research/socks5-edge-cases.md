# SOCKS5 edge cases and real client behaviour

Research for issue [#5](https://github.com/urielsv/ProxySOCKS5/issues/5), feeding the **handshake** work for FR-002–FR-011. It answers three questions: what RFC 1928 and RFC 1929 leave to the implementer, how real **SOCKS clients** negotiate, and which of our behaviours would break them.

Every claim links to a primary source. Source code is pinned to the commit read on the survey date:

| Source | Revision read |
|---|---|
| RFC 1928, RFC 1929, their errata | rfc-editor.org, current text |
| curl `lib/socks.c` | [`264991c`][curl] |
| Chromium `net/socket/socks5_client_socket.cc` | [`f6a3bdd`][cr] |
| Firefox `netwerk/socket/nsSOCKSIOLayer.cpp` (moved from `netwerk/base/`) | [`4158417`][ff] |
| proxychains-ng `src/core.c` | [`0d8f57e`][pc] |
| PySocks `socks.py` | [`c2fa43c`][py] |
| microsocks `sockssrv.c` | [`307950c`][ms] |
| 3proxy `src/socks.c` | [`50cda38`][tp] |
| Dante 1.4.4 (no public VCS; official release tarball) | [`dante-1.4.4.tar.gz`][dante], cited as `path:line` |

## What the RFCs fix and what they leave open

Fixed by the text:

- Method selection message: `METHODS` is "1 to 255" octets ([RFC 1928 §3][r1928-3]). If the server selects `X'FF'` the *client* MUST close ([RFC 1928 §3][r1928-3]).
- Domain names: "The first octet of the address field contains the number of octets of name that follow, there is no terminating NUL octet" ([RFC 1928 §5][r1928-5]). Nothing about length 0, character set, trailing dots or IP literals inside a name.
- `RSV` "must be set to X'00'" ([RFC 1928 §6][r1928-6]).
- `BND.ADDR`/`BND.PORT` in a `CONNECT` reply are "the port number that the server assigned to connect to the target host" and "the associated IP address" ([RFC 1928 §6][r1928-6]). Nothing about what to put in a failure reply.
- On a failure reply "the SOCKS server MUST terminate the TCP connection shortly after sending the reply. This must be no more than 10 seconds after detecting the condition" ([RFC 1928 §6][r1928-6]). After success "the client may now start passing data" ([RFC 1928 §6][r1928-6]), so bytes sent earlier are outside the protocol.
- RFC 1929 subnegotiation: `VER` is `X'01'`; `UNAME` and `PASSWD` are "1 to 255" octets; on a non-zero `STATUS` the server "MUST close the connection" ([RFC 1929 §2][r1929]).

Left open: zero `NMETHODS`, which method wins when several are acceptable, pipelining, empty or invalid names, port 0, unspecified destination addresses, bytes after the request, the `BND` of a failure reply, the subnegotiation status codes beyond "non-zero", and how to close.

Errata: RFC 1928 has one verified erratum, [EID 3198][e3198], which corrects the UDP header overhead for IPv6 from 20 to 22 octets (§7, irrelevant to `CONNECT`, ADR-0005). The other two, EID 8867 and EID 3947, are editorial wording fixes in §6 held for document update ([errata list][e1928]). RFC 1929 has no errata ([errata list][e1929]).

## Clients

| | curl | Chromium | Firefox | proxychains-ng | PySocks |
|---|---|---|---|---|---|
| Methods offered, in order | `00` (unless `CURLOPT_SOCKS5_AUTH` restricts to auth only), `01` if built with GSS-API and enabled, `02` if credentials are set [curl-m] | `00` only, hard-coded [cr-greet] | exactly one: `02` if a proxy username is set, else `00` [ff-m] | `00`, plus `02` when a username is set [pc-m] | `00 02` when username *and* password are non-empty, else `00` [py-m] |
| Accepts the selected method | `00`, `01`, `02` if it offered them; `FF` and anything else fail [curl-m0] | only `00`; any other byte fails [cr-greet-r] | only the one it offered [ff-m0] | `00` or `02`; `FF` is "denied" [pc-m] | `00` or `02`; `FF` raises `SOCKS5AuthError` [py-m] |
| Pipelining (request before method reply) | No. Each message is sent, then its reply read, by the state machine [curl-sm] | No. `GREET_WRITE` → `GREET_READ` → `HANDSHAKE_WRITE` → `HANDSHAKE_READ` [cr-loop] | No. Each write state is followed by a read state [ff-hs] | No. Blocking write, then blocking read of the reply [pc-m] | No. `flush()` then `_readall()` before the next message [py-m] |
| ATYP for hostnames | `socks5://` resolves locally and sends `01`/`04`; `socks5h://` sends `03`, except IP literals, which go as `01`/`04` [curl-req1] [curl-rl] | Always `03`, even for IP literals: `destination_.host()` goes out verbatim [cr-req] | `03` when the proxy resolves names (`network.proxy.socks5_remote_dns`, default `true`), else `01`/`04` [ff-req] [ff-pref] | `03` when `proxy_dns` maps the fake IP back to a name, else `01`/`04` [pc-dns] [pc-req] | `03` with `rdns=True` (default), IP literals as `01`/`04`; names encoded with `idna` [py-addr] |
| Use of `BND.ADDR`/`BND.PORT` | Reads the whole reply, including `BND`, then discards it [curl-resp] | Reads and discards; "no use when doing a tunnel connection" [cr-resp] | Stores it as `mExternalProxyAddr`; a domain `BND` is skipped [ff-bnd] | Reads and discards [pc-resp] | Returned as the socket's `proxy_sockname` [py-m] [py-raddr] |
| Reply codes → user errors | `CURLE_PROXY` with `CURLINFO_PROXY_ERROR` set to `CURLPX_REPLY_*` per code `01`–`08`, `CURLPX_REPLY_UNASSIGNED` above; message "cannot complete SOCKS5 connection to *host*. (*code*)". On `08` with local resolution it retries once with the other IP family [curl-resp] [curl-retry] [curl-err] | Every non-zero code is `ERR_SOCKS_CONNECTION_FAILED`; the code only reaches the NetLog [cr-resp] | `04` and `08` → `PR_BAD_ADDRESS_ERROR` → `NS_ERROR_UNKNOWN_HOST` ("server not found"); `06` → `NS_ERROR_NET_TIMEOUT`; `03` and every other code → `NS_ERROR_CONNECTION_REFUSED` [ff-rep] [ff-nspr] [ff-st] [ff-st2] | Any non-zero code: "socket error or timeout!"; `FF` or an auth failure: "denied" [pc-resp] [pc-log] | `SOCKS5Error("0x05: Connection refused")` from a fixed table of `01`–`08`, "Unknown error" otherwise [py-err] [py-m] |
| RFC 1929 version sent / expected back | Sends `01`; ignores the reply's `VER` byte [curl-auth] [curl-authr] | Not implemented | Sends `01`; requires `01` back [ff-auth] | Sends `01`; accepts `01` or `05` back [pc-m] | Sends `01`; requires `01` back [py-m] |
| Empty username / password | Can send `ULEN=0` and `PLEN=0`: it writes the field only when non-zero [curl-auth] | — | Empty username means no auth offered; an empty password is sent as `PLEN=0` [ff-m] [ff-auth] | Empty username means no auth offered; an empty password is sent as `PLEN=0` [pc-m] | Never offers `02` unless both are non-empty [py-m] |
| Local length checks | Rejects hostnames, users and passwords over 255 bytes [curl-m] [curl-auth] | `checked_cast<uint8_t>` on the host length [cr-req] | 255-byte limits on host, user, password [ff-auth] [ff-req] | 255-byte limits [pc-dns] | none; on Python 3, `chr(n).encode()` turns a length of 128 or more into two UTF-8 bytes, so long names and credentials are misframed [py-m] [py-addr] |

Notes that matter for us:

- Chromium cannot authenticate at all. With no-auth off (ADR-0008) it gets `05 FF` and shows `ERR_SOCKS_CONNECTION_FAILED`. Firefox and curl without credentials hit the same path.
- curl and proxychains offer `00` before `02`. FR-009 picks `02` whenever it is offered, so these clients authenticate even with no-auth on.
- curl reads the full reply, `BND` included, before it looks at `REP` [curl-resp]. A short failure reply makes curl report "SOCKS5 response is incomplete" instead of the real code.
- Chromium rejects a reply whose `RSV` is not `00` [cr-resp].
- curl converts IDNs to ASCII before proxy setup when built with IDN support [curl-idn]; PySocks uses Python's `idna` codec [py-addr]. No client in the survey strips a trailing dot in its SOCKS code.

## Edge cases and what reference servers do

| Edge case | RFC | microsocks | 3proxy | Dante 1.4.4 |
|---|---|---|---|---|
| `NMETHODS = 0` | `METHODS` is 1–255 octets | Loop never runs → `05 FF`, close [ms-m] | Loop never runs → `05 00`, or `05 FF` when strict authentication (`needuser > 1`) is configured [tp-m] | `selectmethod()` returns "no acceptable" for zero offers → `05 FF`, close (`sockd/sockd_util.c:61`, `sockd/sockd_protocol.c:519-639`) |
| Method preference | silent | First offered method the server accepts, in **client** order [ms-m] | `02` if offered and users are configured [tp-m] | **Server** order from the rule's method list (`sockd/sockd_util.c:66`) |
| Pipelined messages in one segment | silent | Breaks: each `recv()` is parsed as exactly one message and the rest of the buffer is dropped [ms-hs] | Works: parses byte by byte from a buffered reader [tp-m] | Works: reads exactly the bytes the next field needs, non-blocking (`include/sockd.h:230-275`) |
| Domain length 0 | silent | Empty name goes to the resolver, which fails → `01` [ms-req] | Empty name fails `getip46()` → `04` [tp-req] [tp-rep] | Parsed into an empty C string (`sockd/sockd_protocol.c:852-871`); the later failure was not traced |
| Trailing dot | silent | Passed to `getaddrinfo()` unchanged [ms-req] | Passed unchanged [tp-req] | Passed unchanged (`sockd/sockd_protocol.c:852-871`) |
| Non-ASCII, NUL, control bytes in the name | silent | Copied as is; an embedded NUL truncates the C string [ms-req] | `badhostname()` rejects bytes ≤ `0x20` and `0x7F`, allows ≥ `0x80`, and runs *after* resolution → `01` [tp-req] [tp-bad] | Copied as is; NUL truncates (`sockd/sockd_protocol.c:862-867`) |
| Port 0 | silent | No check; the connect result decides the reply [ms-req] | `CONNECT` to port 0 is refused → code `461` → reply `01` [tp-port] [tp-rep] | No check in the parser (`sockd/sockd_protocol.c:874-895`) |
| `0.0.0.0` / `::` as destination | silent | No check [ms-req] | Refused for `CONNECT` → `01` [tp-null] [tp-rep] | not traced |
| `RSV ≠ 0` in the request | "must be" `00` | Rejected → `01` [ms-req] | Read and ignored [tp-req] | not traced |
| Bytes after the request | outside the protocol | Dropped if they share the request's `recv()` [ms-hs] | Left unread by the parser [tp-req] | Left in the socket for the relay (reads exactly the request length, `include/sockd.h:242-275`) |
| Reply `BND`, success | "server assigned" address | Always `01 0.0.0.0:0` [ms-ok] [ms-err] | `getsockname()` of the destination-side socket; `04` for IPv6 [tp-bnd] | Local address of the destination-side socket (`sockd/sockd_request.c:1971`) |
| Reply `BND`, failure | silent | `01 0.0.0.0:0` [ms-err] | `getsockname()` of the client socket, so `04` when the client came over IPv6 [tp-bnd] | Echo of the requested `DST`, so possibly ATYP `03` (`sockd/sockd_request.c:903`) |
| Errno → reply code | §6 list | `ETIMEDOUT` → `06`, `ECONNREFUSED` → `05`, `ENETUNREACH` → `03`, `EHOSTUNREACH` → `04`, `EAFNOSUPPORT` → `08`, DNS failure → `01` [ms-errno] | Internal codes bucketed: DNS failure → `04`, unknown ATYP → `08`, else by decade [tp-rep] | `ENETUNREACH` → `03`, `EHOSTUNREACH` → `04`, `ECONNREFUSED`/`ECONNRESET` → `05`, `ETIMEDOUT` → `06`, else `01` (`lib/util.c:126-148`) |
| RFC 1929 `VER ≠ 01` | `01` | `01 01`, close [ms-cred] [ms-hs] | Session ends (code `412`) [tp-m] | Error, close (`sockd/method_uname.c:205-231`) |
| `ULEN = 0` or `PLEN = 0` | 1–255 | Rejects any subnegotiation shorter than 5 bytes, which catches some empty-field cases but not all [ms-cred] | Accepted; fields skipped when zero [tp-m] | Accepted at parse time (`sockd/method_uname.c:250-270`) |
| Subnegotiation result timing | `STATUS` then close on failure | Real result, `01 02` on bad credentials [ms-cred] | Always answers `01 00`, checks credentials after the request and fails there [tp-m] | Answers `01 00` early unless the password database is unique, then may fail later (`sockd/method_uname.c:318-345`) |
| Close after an error reply | ≤ 10 s | Blocking `write()`, then `close()` at once [ms-err] [ms-hs] | Sends the reply, logs, returns [tp-rep] | `send_failure()` then the session is deleted (`sockd/sockd_protocol.c:174-200`, `sockd/sockd_negotiate.c:613-660`) |

One TCP detail applies to every "reply then close" path: if a host closes "while received data is still pending in TCP, or if new data is received after CLOSE is called, its TCP SHOULD send a RST to show that data was lost" ([RFC 1122 §4.2.2.13][r1122]). A RST can make the peer discard the reply before the client reads it, so an immediate `close()` with unread client bytes can lose the reply.

## Recommendations

Each item names the requirement it refines. Items marked *decision* need the team to agree, and may need an ADR or a change to a requirement tagged `origin: team`.

1. **FR-009, FR-011: parse the handshake as a byte stream.** Consume exactly one message from the session's read buffer, keep the remainder, and run the state machine again while bytes remain. No surveyed client pipelines, but this is the Dante and 3proxy behaviour and avoids the microsocks failure mode. It also follows from the non-blocking rule and from NFR-003, which requires parsers to accept input split at any byte boundary (C-005, NFR-007).
2. **FR-009: choose by server preference, never client order.** Pick `02` if offered, else `00` if no-auth is on, else `05 FF`. Treat `NMETHODS = 0` the same way: send `05 FF`, then close (as Dante and microsocks do). Document for the demo that Chromium, and Firefox or curl without credentials, get `05 FF` while no-auth is off.
3. **FR-011 (decision, wording):** "reply `0x01` when a reply is already possible" needs a per-phase reading. During method negotiation the only possible answer is `05 FF`. During subnegotiation it is `01` plus a non-zero status. A reply code exists only after the request. Proposed wording: malformed method message → `05 FF` and close; malformed subnegotiation → close without reply; malformed request → reply `01` and close.
4. **FR-002, FR-010: answer the subnegotiation with `VER = 01`.** Firefox and PySocks reject anything else. Accept only `VER = 01` from the client; any other value is malformed (item 3).
5. **FR-010: treat `ULEN = 0` and `PLEN = 0` as well-framed failed logins, not framing errors.** curl, Firefox and proxychains can send an empty password. Parse the message, answer `01 01`, close, and write the failed-authentication **access record** (FR-042). Report the real result at once; do not answer `01 00` and fail later as 3proxy and Dante can, which hides the cause from the user.
6. **FR-005, NFR-013: validate ATYP `03` names before the resolver.** Length 0 or a lone `.` → reply `01`. Reject NUL, bytes ≤ `0x20` and `0x7F` → `01`: all three reference servers let an embedded NUL truncate the name, which would make the access record disagree with the name resolved. *Decision:* also reject bytes ≥ `0x80`. Every surveyed client that handles IDNs sends punycode. Pass a trailing dot to the resolver unchanged and log the name as received.
7. **FR-003, FR-004, FR-005: recognise IP literals inside ATYP `03`.** Chromium sends every host as a name, including `127.0.0.1` and `::1`. Try `inet_pton()` for both families first and connect directly, skipping the resolver pool (ADR-0004).
8. **FR-003–FR-005, FR-007: refuse port 0 and the unspecified addresses (`0.0.0.0`, `::`) without connecting**, with reply `01` as 3proxy does.
9. **FR-003–FR-005 (decision, security):** any authenticated user can `CONNECT` to `127.0.0.1` and reach the management port, which ADR-0007 keeps on loopback for safety. The reference servers leave this to access rules. Consider denying loopback destinations by default with reply `02`, behind a setting; this needs an ADR and an `origin: team` requirement.
10. **FR-007, FR-008, FR-011: always send a complete reply.** That means `VER 05`, `RSV 00` (Chromium checks it) and a valid ATYP with its address and port, because curl reads the full reply before it looks at `REP`. On failure, send `01 0.0.0.0:0` (10 bytes; all five clients parse it). On success, send the `getsockname()` of the destination-side socket with ATYP `04` for IPv6; all five clients parse ATYP `04`. Convert IPv4-mapped IPv6 addresses to ATYP `01`.
11. **FR-007 (decision):** keep the current mapping, but note what users see. Firefox shows `04` as "server not found", which fits name-resolution failure but misleads for a connect timeout. Dante and microsocks map `ETIMEDOUT` to `06`, which Firefox shows as a timeout. Keep `08` strictly for an unknown ATYP: curl takes `08` as "try the other IP family" when it resolves locally [curl-retry].
12. **FR-008, FR-010, FR-011 and every failure path: close in a way that delivers the reply.** Queue the reply and flush it through the selector, accepting partial writes. Then `shutdown(SHUT_WR)`, read and discard client bytes until EOF or a linger timer, and close. Cap the whole sequence at 10 s ([RFC 1928 §6][r1928-6]). This avoids the RST described in RFC 1122 §4.2.2.13, and the non-blocking flush avoids the blocking writes all three reference servers use.
13. **FR-003–FR-005: keep bytes that follow the request.** Hold them in the session buffer and forward them to the destination after a success reply; drop them on failure. The RFC does not allow early data, but holding it costs nothing, and the fixed-size session buffer bounds the memory (NFR-003).
14. **FR-006:** applies only to ATYP `03`. curl's `socks5://` and Firefox with remote DNS off send an address the client already chose.
15. **FR-011: reject `RSV ≠ 00` in the request with `01`**, as microsocks does. No surveyed client sends anything but `00`.
16. **Tests:** each row of the edge-case table becomes a case in `tools/conformance/`, plus one curl `socks5h://` run, one Firefox remote-DNS run and one Chromium run with no-auth on.

## References

- [r1928-3]: RFC 1928 §3, Procedure for TCP-based clients, https://www.rfc-editor.org/rfc/rfc1928#section-3
- [r1928-5]: RFC 1928 §5, Addressing, https://www.rfc-editor.org/rfc/rfc1928#section-5
- [r1928-6]: RFC 1928 §6, Replies, https://www.rfc-editor.org/rfc/rfc1928#section-6
- [r1929]: RFC 1929 §2–§3, https://www.rfc-editor.org/rfc/rfc1929
- [r1122]: RFC 1122 §4.2.2.13, https://www.rfc-editor.org/rfc/rfc1122#section-4.2.2.13
- [e1928]: https://www.rfc-editor.org/errata/rfc1928 · [e3198]: https://www.rfc-editor.org/errata/eid3198 · [e1929]: https://www.rfc-editor.org/errata/rfc1929
- [dante]: https://www.inet.no/dante/files/dante-1.4.4.tar.gz

[r1928-3]: https://www.rfc-editor.org/rfc/rfc1928#section-3
[r1928-5]: https://www.rfc-editor.org/rfc/rfc1928#section-5
[r1928-6]: https://www.rfc-editor.org/rfc/rfc1928#section-6
[r1929]: https://www.rfc-editor.org/rfc/rfc1929
[r1122]: https://www.rfc-editor.org/rfc/rfc1122#section-4.2.2.13
[e1928]: https://www.rfc-editor.org/errata/rfc1928
[e3198]: https://www.rfc-editor.org/errata/eid3198
[e1929]: https://www.rfc-editor.org/errata/rfc1929
[dante]: https://www.inet.no/dante/files/dante-1.4.4.tar.gz

[curl]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c
[curl-m]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L568-L622
[curl-m0]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L624-L681
[curl-auth]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L683-L734
[curl-authr]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L736-L759
[curl-req1]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L761-L828
[curl-resp]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L929-L1021
[curl-sm]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L1040-L1158
[curl-retry]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L1158-L1190
[curl-err]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L1272-L1275
[curl-rl]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/socks.c#L1396-L1410
[curl-idn]: https://github.com/curl/curl/blob/264991c1ca7398141d5d603e792ca0974cea0854/lib/url.c#L1986-L1989

[cr]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc
[cr-loop]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc#201
[cr-greet]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc#254
[cr-greet-r]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc#302
[cr-req]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc#337
[cr-resp]: https://chromium.googlesource.com/chromium/src/+/f6a3bddb125d1acb4a4839e1ebca0a224e4dbbb5/net/socket/socks5_client_socket.cc#405

[ff]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp
[ff-nspr]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L380-L396
[ff-m]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L733-L749
[ff-m0]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L751-L779
[ff-auth]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L781-L838
[ff-req]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L840-L889
[ff-rep]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L922-L999
[ff-bnd]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L1001-L1036
[ff-hs]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/socket/nsSOCKSIOLayer.cpp#L1040
[ff-st]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/base/nsSocketTransport2.cpp#L169-L240
[ff-st2]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/netwerk/base/nsSocketTransport2.cpp#L1730-L1739
[ff-pref]: https://github.com/mozilla-firefox/firefox/blob/4158417dea796e9d702a01e278d551921d77e9a8/modules/libpref/init/StaticPrefList.yaml#L16492-L16495

[pc]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c
[pc-dns]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c#L200-L218
[pc-m]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c#L323-L373
[pc-req]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c#L374-L395
[pc-resp]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c#L397-L424
[pc-log]: https://github.com/rofl0r/proxychains-ng/blob/0d8f57e7d8c007804d6dff085a88d8eff5aad2ca/src/core.c#L585-L594

[py]: https://github.com/Anorov/PySocks/blob/c2fa43cbe1091e799e248e8e4433978916791a8b/socks.py
[py-err]: https://github.com/Anorov/PySocks/blob/c2fa43cbe1091e799e248e8e4433978916791a8b/socks.py#L101-L110
[py-m]: https://github.com/Anorov/PySocks/blob/c2fa43cbe1091e799e248e8e4433978916791a8b/socks.py#L446-L542
[py-addr]: https://github.com/Anorov/PySocks/blob/c2fa43cbe1091e799e248e8e4433978916791a8b/socks.py#L544-L587
[py-raddr]: https://github.com/Anorov/PySocks/blob/c2fa43cbe1091e799e248e8e4433978916791a8b/socks.py#L589-L603

[ms]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c
[ms-req]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L128-L162
[ms-errno]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L161-L187
[ms-m]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L229-L253
[ms-err]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L262-L267
[ms-cred]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L300-L315
[ms-hs]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L317-L354
[ms-ok]: https://github.com/rofl0r/microsocks/blob/307950cb1296b521fe86384fd695062ade5304b5/sockssrv.c#L350

[tp]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c
[tp-m]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L53-L94
[tp-req]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L95-L146
[tp-null]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L120-L125
[tp-port]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L175-L176
[tp-bnd]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L276-L299
[tp-rep]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/socks.c#L310-L327
[tp-bad]: https://github.com/3proxy/3proxy/blob/50cda3869c7d2849489387ed79b972e023969e84/src/common.c#L550-L557
