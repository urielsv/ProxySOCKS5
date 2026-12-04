# Resolved addresses are tried one at a time, in resolver order

When a domain name resolves to several addresses (FR-006), the connector tries them one after another, in `getaddrinfo()` order, which already follows the RFC 6724 destination address selection rules. Each attempt is a non-blocking `connect` with a 5 s deadline, and attempts never overlap. The reply reports `0x05` if any attempt was refused (the host exists and answered), otherwise the last failure. The number of attempts per request and the fallbacks are counted as metrics (FR-021).

This meets §1.4 with the least state per session: one destination socket at a time, one deadline, and one error to keep.

## Considered options

- **Happy Eyeballs (RFC 8305).** Starts an IPv4 attempt 250 ms after the IPv6 one and keeps the first to succeed. It hides broken IPv6 quickly, but needs several sockets per session, cancellation of the losers, and more states. The statement asks for fallback, not latency. Listed in `docs/extensions.md`.
- **Report the first failure.** Usually the least useful, since later attempts saw the same host from other addresses.

## Consequences

- A name with N dead addresses can take up to N × 5 s; the handshake deadline does not cover the connect phase, which has its own per-attempt deadlines.
- IP literals (ATYP `0x01`, `0x04`, or an IP literal sent as ATYP `0x03`, FR-016) make exactly one attempt.
