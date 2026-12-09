# Session state machine with per-phase deadlines and a lingering close

Each session is one `stm` state machine driven by selector events on its two descriptors. Every state declares its read/write interest and its deadline, so a peer can never hold a session in any state forever (NFR-008).

```text
accept
  │
HELLO_READ ──► HELLO_WRITE ──► AUTH_READ ──► AUTH_WRITE ──► REQUEST_READ
  │  (00 chosen) └──────────────────────────────────────────►  │
  │                                                            ├─ IP literal ─► CONNECTING
  │                                                            └─ name ──────► RESOLVING ──► CONNECTING
  │                                                                                           │  (next address on failure)
  │                                                                                     REPLY_WRITE ──► RELAY ──► DONE
  └─ any failure with a reply to send ──► FAIL_WRITE ──► LINGER ──► DONE
     any failure without one (bad sub-negotiation, peer reset) ────► DONE
```

| State | Interest | Deadline |
|---|---|---|
| `HELLO_*`, `AUTH_*`, `REQUEST_READ` | client read or write | handshake: 10 s from accept |
| `REPLY_WRITE` | client write | fresh handshake timeout from successful connect |
| `RESOLVING` | none (waits for the resolver completion) | name resolution: 5 s |
| `CONNECTING` | destination write | connection attempt: 5 s each |
| `RELAY` | read on each side while the other side's buffer has room; write while its own has data | relay idle: 300 s since the last byte either way |
| `FAIL_WRITE`, `LINGER` | client write, then client read (discarded) | 10 s for both together |

## Rules

- **Parsers are byte streams.** `HELLO_READ`, `AUTH_READ` and `REQUEST_READ` feed whatever arrived into their parser and leave the remainder in the buffer; a state transition re-runs the next parser on that remainder (FR-011).
- **Half-close in the relay.** EOF on one side is forwarded as `shutdown(SHUT_WR)` to the other once its buffer has drained. The session ends when both directions are closed, or on an error or the idle deadline.
- **Lingering close.** After a failure reply: flush it, `shutdown(SHUT_WR)`, discard client input until EOF, close (FR-015). This avoids a reset that would destroy the reply before the client reads it.
- **Access records.** One record when a session that reached `REQUEST_READ` enters `DONE`, with the reply code it got; one record at the moment an authentication fails (FR-040–FR-042).
- **Interruptions.** Deleting a user (FR-032) and shutdown (FR-012) move every affected session to `DONE` directly. Sessions waiting in `RESOLVING` set their job's cancellation flag (ADR-0004).
- **One deadline per registration.** The selector stores one deadline per descriptor; a state change resets it.

## Considered options

- **One timeout for the whole handshake, including resolve and connect.** Simpler, but a name with several dead addresses would hit it after two attempts and break FR-006.
- **Close immediately after a failure reply.** What microsocks does; clients sometimes see a reset instead of the reply.

## Consequences

- The state machine diagram above is the source for the report's design section; the drawn version goes in `docs/diagrams/`.
