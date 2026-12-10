# Possible extensions

Capabilities the team deliberately deferred. This file feeds section 5 of the report (BR-002). Each entry says why it was deferred and what it would take.

| Extension | Deferred because | What it would take | Decision |
|---|---|---|---|
| `BIND` command | Not required (§1.3); unused by mainstream clients | Second listening socket per request, two replies, peer-restricted accept | ADR-0005 |
| `UDP ASSOCIATE` command | Not required; a separate UDP relay subsystem | UDP socket per association, encapsulation header, fragmentation policy, lifetime tied to the TCP session | ADR-0005 |
| epoll / kqueue selector backends | `poll()` is not the bottleneck at the required scale. Evidence, A2 of 2026-12-10 (development runs on macOS, `docs/report/stress/`): the idle variant held 4000 sessions and stopped when the host's 16 384 loopback ports ran out, two per proxied session (the direct reference recorded `ephemeral-ports`; proxied sessions got reply `0x01` from failed upstream connects); the active variant held 2000 sessions and failed at 4000 on echo p99 (P6, 230 ms), cause unclassified because macOS gives no proxy CPU sample. Profile the active case on Linux before deciding | Two backends behind the selector API, chosen at build time | ADR-0003 |
| Persisting users and settings | Volatile state is allowed; file writes can block | Write-and-rename to a protected file, done off the event loop | ADR-0009 |
| Startup configuration file | Arguments document still pending (BR-010) | A small validated format, documented next to the options | ADR-0009 |
| TLS for the management protocol | Needs an approved library (C-003) | OpenSSL or mbedTLS approval, certificate options | ADR-0006 |
| GSSAPI authentication (RFC 1961) | Not required; heavy dependency | A GSS-API library and Kerberos test setup | — |
| Own non-blocking DNS client | Bounded pool meets the need with far less risk | DNS wire format, resolv.conf, retries, TCP fallback | ADR-0004 |
| Per-user access rules (allow/deny destinations) | Not required | Rule syntax in the management protocol; reply `0x02` on deny | — |
| Per-user bandwidth or session quotas | Not required | Token buckets per user in the relay | — |
| Dissectors beyond POP3 (FTP, HTTP Basic, SMTP AUTH) | Statement asks for POP3 at least | One dissector per protocol behind the D2 interface | — |
| Metrics export (Prometheus text format) | Management protocol covers monitoring | A read-only HTTP endpoint, or a management command emitting the format | — |

| Happy Eyeballs (RFC 8305) connection racing | Sequential attempts meet §1.4 with simpler state | Staggered parallel attempts with cancellation, IPv6-first interleaving | ADR-0018 |
| Configurable destination access rules beyond loopback | Only the management port needed protecting in D1 | CIDR allow/deny lists per role, managed at runtime | ADR-0019 |
