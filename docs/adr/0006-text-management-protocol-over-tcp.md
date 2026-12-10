# The management protocol is line-based text over TCP

The management protocol is our own text protocol over TCP in the style of POP3: ASCII command lines ending in CRLF, single-line replies starting with `+OK` or `-ERR`, multi-line replies terminated by a line holding a single `.` (with dot-stuffing). A session opens with a greeting that carries the protocol version, then requires admin authentication (FR-052). It listens on `127.0.0.1:8080` by default (the course material's defaults) and is specified as an RFC-style document in `docs/rfc/` (FR-051).

## Considered options

- **Text over TCP (chosen).** Debuggable by hand with `nc` or `telnet`, which also helps during the live demo (BR-006). TCP gives ordering, reliability and a session to attach authentication to. Parsing reuses the parser engine from the course material, and line length limits keep memory bounded.
- **Binary over TCP with length-prefixed frames.** Compact and trivially parsed, but opaque on the wire and harder to demonstrate and document.
- **Binary over UDP.** Stateless and simple to serve, but we would own loss, retransmission, replay protection and per-datagram authentication.
- **HTTP with JSON.** Familiar tooling, but requires a correct HTTP/1.1 parser (chunking, headers, keep-alive) and a JSON encoder: much more surface for no grading benefit.

## Consequences

- The greeting's version lets the client detect mismatches; incompatible changes bump it.
- Everything is plaintext. Exposure is limited by binding to loopback by default (ADR-0007); TLS is listed in `docs/extensions.md` because it would need an approved library.
- The management client is a thin shell over the same command set, so every command is testable both by hand and through the client.
- The line framer is hand-written instead of built on the course parser engine: framing needs a byte counter and a copy into a fixed buffer, which the engine's events do not carry (spec 0005). Line limits still bound memory, so the decision stands.
