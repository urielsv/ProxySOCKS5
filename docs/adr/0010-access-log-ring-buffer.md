# Access records go through an in-memory ring buffer drained by the selector

Each access record (FR-041) is formatted into a bounded in-memory ring buffer. The selector drains the buffer to the log descriptor (stdout by default) when that descriptor is writable, at most one bounded chunk per loop iteration. The last N records stay queryable through the management protocol (FR-043). One record is written when a session ends, and one for each failed authentication (FR-042).

Session code never calls `write()` on the log, so a slow sink cannot stall a session mid-handshake or mid-relay. One limit remains: a regular file always polls as writable and ignores `O_NONBLOCK`, so a drain to a file can still wait on the disk. Writes land in the page cache and are small and bounded, which keeps that wait short; an operator who needs a strict guarantee points the log at a pipe (`./socks5d | tee access.log`), which is truly non-blocking. The report lists this as a known limitation.

## Record format

One line per record, space-separated, fields in a fixed order, unknown values as `-`:

```
2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
```

timestamp, username, client address, destination as requested, address actually connected, reply code, bytes client→destination, bytes destination→client, duration in seconds. Usernames are restricted (NFR-013), so a field can never contain a space or a newline.

## Considered options

- **`fprintf` to a file from session code.** Simplest, but blocking.
- **syslog.** Standard, but `syslog()` may block on the socket and is configured outside the project.
- **A dedicated logging thread.** Avoids blocking, but adds a second thread type and shared state beyond the resolver pool (NFR-001).

## Consequences

- When the ring is full the oldest undrained records are dropped and a `log_dropped` metric counts them; the proxy never blocks to log.
- Because stdout is the default sink, `./socks5d > access.log` works, and the lab tails it live (ADR-0016).
