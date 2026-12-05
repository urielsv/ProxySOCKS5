# Functional requirements

Conventions in [README.md](README.md). Terms in **bold** are defined in [GLOSSARY.md](../../GLOSSARY.md).

## SOCKSv5 proxy

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-001 | The **proxy** MUST serve at least 500 concurrent **sessions** simultaneously. *(team)* The target is 1000 (the default max-clients **setting**, NFR-009). | §1.1 | statement | D1 |
| FR-002 | The **proxy** MUST support username/password **authentication** as defined in RFC 1929. | §1.2 | statement | D1 |
| FR-003 | The **proxy** MUST support the `CONNECT` command to **destinations** given as IPv4 addresses (ATYP `0x01`). | §1.3 | statement | D1 |
| FR-004 | The **proxy** MUST support `CONNECT` to **destinations** given as IPv6 addresses (ATYP `0x04`). | §1.3 | statement | D1 |
| FR-005 | The **proxy** MUST support `CONNECT` to **destinations** given as domain names (ATYP `0x03`) that resolve to IPv4 addresses, IPv6 addresses or both. | §1.3 | statement | D1 |
| FR-006 | When a domain name resolves to several addresses, the **proxy** MUST make a **connection attempt** to each address in resolver order until one succeeds or all fail. *(team)* Attempts run one at a time, never overlapping, each bounded by the connect timeout (NFR-008). The **reply** reports `0x05` if any attempt was refused, otherwise the last failure (ADR-0018). Applies only to ATYP `0x03`. | §1.4 | statement | D1 |
| FR-007 | The **proxy** MUST report every failure to the **SOCKS client** with the most specific RFC 1928 reply code. *(team)* The mapping: denied by policy (FR-013) → `0x02`; no route / `ENETUNREACH` → `0x03`; `EHOSTUNREACH` or name resolution failure → `0x04`; `ECONNREFUSED` → `0x05`; connect timeout (`ETIMEDOUT` or our deadline) → `0x06`; unsupported command → `0x07`; unsupported ATYP → `0x08`; invalid destination (FR-016) and anything else → `0x01`. | §1.5 | statement | D1 |
| FR-008 | The **proxy** MUST answer `BIND` (`0x02`) and `UDP ASSOCIATE` (`0x03`) with reply code `0x07` (command not supported) and close the **session**. | ADR-0005 | team | D1 |
| FR-009 | During **method negotiation** the **proxy** MUST select `0x02` (username/password) when offered. It MUST select `0x00` (no authentication) only when the no-auth **setting** is enabled. It MUST answer `0xFF` and close when no offered method is acceptable. | ADR-0008 | team | D1 |
| FR-010 | On a failed RFC 1929 **authentication** the **proxy** MUST answer `VER 0x01` with a non-zero status and close the **session**. An empty username or password (`ULEN`/`PLEN` = 0) is a failed login, not a framing error. The **proxy** always answers with `VER 0x01` and accepts only `VER 0x01`. | RFC 1929, ADR-0007 | team | D1 |
| FR-011 | The **proxy** MUST reject malformed **handshake** messages per phase. A malformed **method negotiation** message gets `05 FF` and a close. A malformed authentication sub-negotiation is closed without an answer. A malformed **request** (wrong version, `RSV ≠ 0x00`, truncated or oversized fields) gets reply `0x01` and a close. Handshake parsers consume input as a byte stream, one message at a time, keeping any remainder. | RFC 1928 | team | D1 |
| FR-013 | The **proxy** MUST deny **destinations** in `127.0.0.0/8`, `::1`, `::ffff:127.0.0.0/104` and its own listening addresses with reply `0x02`, unless the allow-loopback **setting** is on (default off). | ADR-0019 | team | D1 |
| FR-014 | Bytes the **SOCKS client** sends after the **request** MUST be kept and forwarded to the **destination** after a successful **reply**, and discarded on failure. | Research #5 | team | D1 |
| FR-015 | Every failure **reply** MUST be complete (`VER`, `REP`, `RSV 0x00`, ATYP `0x01`, `0.0.0.0:0`) and delivered before closing: flush it through the selector, `shutdown(SHUT_WR)`, discard client input until EOF, then close, with the whole sequence capped at 10 s. A success **reply** carries the local address of the **destination side**, as ATYP `0x01` for IPv4 and IPv4-mapped addresses, or `0x04` for IPv6. | RFC 1928 §6, RFC 1122 §4.2.2.13 | team | D1 |
| FR-016 | The **proxy** MUST validate the **destination** before connecting. Reply `0x01` for: an empty domain name or a lone `.`; a name containing bytes ≤ `0x20`, `0x7F` or ≥ `0x80`; port 0; and the unspecified addresses `0.0.0.0` and `::`. A domain name that parses as an IPv4 or IPv6 literal (`inet_pton`) MUST be connected directly, without the resolver. | Research #5, NFR-013 | team | D1 |
| FR-012 | On `SIGINT` or `SIGTERM` the **proxy** MUST stop accepting, close every **session** and **management session**, flush the **access log** and exit with status 0. | — | team | D1 |

## Metrics

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-020 | The **proxy** MUST keep these **metrics**: historical **session** count, current concurrent **session** count, and total bytes relayed. | §1.6a–c | statement | D1 |
| FR-021 | The **proxy** SHOULD also keep: peak concurrent **sessions**; bytes split client→destination and destination→client; bytes per **user**; **authentication** successes and failures; a count per reply code; name resolution latency; **connection attempts** and how many needed more than one address; file descriptors in use; uptime. | §1.6d | statement | D1 |
| FR-022 | **Metrics** MAY be volatile: they reset when the **proxy** restarts. | §1.6 | statement | D1 |

## Runtime management

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-030 | The **proxy** MUST let an admin add, delete and list **users**, change a **user**'s password and change a **user**'s **role** at runtime, without restarting. | §1.7 | statement | D1 |
| FR-031 | The **proxy** SHOULD let an admin change these **settings** at runtime: no-auth enabled, I/O buffer size (applies to new **sessions**), every timeout in NFR-008, max clients, log level, and **dissectors** enabled. | §1.7 | statement | D1 |
| FR-032 | Deleting a **user** MUST close that **user**'s open **sessions** by default; a **setting** MAY keep them open. | ADR-0007 | team | D1 |
| FR-033 | The **user store** MUST reject deleting or demoting the last admin, and an admin deleting themselves. | ADR-0007 | team | D1 |
| FR-034 | The **user store** and **settings** MAY be volatile: runtime changes are lost on restart and the command line seeds the next start. | ADR-0009 | team | D1 |

## Access log

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-040 | The **proxy** MUST write an **access record** for every **session** that reaches the **request**, when the **session** ends, so an administrator can tell which **user** reached which **destination** and when. | §1.8 | statement | D1 |
| FR-041 | *(team)* An **access record** MUST hold: UTC timestamp (ISO 8601), username (or `-`), client address and port, **destination** as requested, the address actually connected, reply code, bytes in each direction, duration. | §1.8, ADR-0010 | team | D1 |
| FR-042 | The **proxy** MUST write an **access record** for every failed **authentication**, without the password. | ADR-0010 | team | D1 |
| FR-043 | An admin MUST be able to query the most recent **access records** through the **management protocol**. | ADR-0010 | team | D1 |

## Management protocol and client

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-050 | The **proxy** MUST expose the **management protocol** on a separate listening address and port, covering FR-020–FR-043. | §1.6, §1.7, §2.5 | statement | D1 |
| FR-051 | The **management protocol** MUST be specified in an RFC-style document in `docs/rfc/`. | §2.5 | statement | D1 |
| FR-052 | A **management session** MUST start with a versioned greeting and MUST require **authentication** by an admin before any other command. | ADR-0006, ADR-0007 | team | D1 |
| FR-053 | The team MUST provide a **management client** covering every command of the **management protocol**. | §2.5 | statement | D1 |
| FR-054 | The **management client** SHOULD offer a watch mode that refreshes **metrics** periodically. | ADR-0016 | team | D1 |
| FR-055 | The **management client** MUST use the same non-blocking selector as the **proxy** for all socket I/O. | ADR-0020 | team | D1 |

## Dissectors

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| FR-060 | The **proxy** MUST watch **relay** traffic and produce **credential records** for at least POP3 (`USER`/`PASS`), in the manner of ettercap. | §1.9 | statement | D2 |
| FR-061 | **Dissectors** MUST be switchable on and off, at startup (`-N`) and at runtime (FR-031). | §1.9 | team | D2 |
| FR-062 | **Credential records** MUST be queryable through the **management protocol** by admins only. | §1.9 | team | D2 |
