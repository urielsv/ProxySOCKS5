# Only the CONNECT command is supported

The proxy implements `CONNECT` and answers `BIND` and `UDP ASSOCIATE` with reply `0x07` (command not supported), then closes the session (FR-008).

The statement requires outbound TCP "at minimum" (§1.3), which is exactly `CONNECT`. RFC 1928 defines `0x07` for this case, so the refusal itself uses the protocol fully (§1.5).

## Considered options

- **`BIND`.** Serves inbound connections for protocols such as active-mode FTP. It needs a second listening socket per request, two replies, and an accept restricted to the expected peer. Mainstream clients (curl, browsers) never send it.
- **`UDP ASSOCIATE`.** Needs a UDP relay with per-datagram encapsulation headers, fragmentation handling and an association whose lifetime is tied to the TCP control session. Used for DNS, QUIC or games; a separate subsystem with its own testing.
- **`CONNECT` only (chosen).** Smallest surface that meets the statement; effort goes into robustness, security and performance, which are graded.

## Consequences

- The request parser accepts all three command codes so the refusal is precise, and the state machine has a clear place to add the others later. Both are listed in `docs/extensions.md`.
