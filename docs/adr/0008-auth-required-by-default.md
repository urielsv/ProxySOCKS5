# Username/password authentication is required by default

During method negotiation the proxy selects `0x02` (username/password). It selects `0x00` (no authentication) only when the no-auth setting is on; that setting is off by default and can be turned on at runtime through the management protocol, or at startup with an option once the arguments document allows it. When no offered method is acceptable the proxy answers `0xFF` and closes (FR-009).

Two reasons. A proxy listening on `0.0.0.0:1080` without authentication is an open relay: anyone who finds it can send spam or attacks that trace back to our address. And the access log must say *who* reached a site (§1.8); without authentication it only has an IP address, which may be shared or behind NAT.

## Considered options

- **Required by default, no-auth opt-in (chosen).** Safe by default; on demo day, enabling no-auth is one command or one option.
- **No-auth only while the user store is empty.** Works out of the box, but a server started without users is silently an open relay.
- **Always offer both.** Clients that prefer `0x00` would never authenticate, which defeats the access log.

## Consequences

- When no-auth is active on a non-loopback address the proxy logs a warning at startup and whenever the setting is turned on.
- A proxy started with no users and no-auth off rejects every session; it logs a warning saying so.
- Sessions without authentication are recorded with username `-`.
