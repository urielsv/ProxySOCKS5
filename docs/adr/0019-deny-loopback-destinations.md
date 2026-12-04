# Loopback destinations are denied by default

By default the proxy refuses `CONNECT` to `127.0.0.0/8`, `::1`, IPv4-mapped loopback (`::ffff:127.0.0.0/104`) and its own listening addresses, with reply `0x02` (connection not allowed by ruleset). The check runs on the final address of every connection attempt, so a domain name that resolves to loopback is denied too. The `allow-loopback` setting (default off) lifts the rule for local development (FR-013).

ADR-0007 keeps the management protocol on loopback to protect it. Without this rule any authenticated SOCKS user could `CONNECT 127.0.0.1:8080` and reach it through the proxy, and could also reach any other service bound to the proxy host's loopback.

## Considered options

- **Allow everything, as Dante and 3proxy do without access rules.** Leaves the management port one `CONNECT` away from every user.
- **Full CIDR allow/deny lists.** More general, but a rule language and its management commands are not needed for D1. Listed in `docs/extensions.md`.

## Consequences

- Local tests and the lab use mock destinations on non-loopback addresses (the Docker network), or turn on `allow-loopback`.
- Denied requests are counted per reply code and logged in the access record like any other failure.
