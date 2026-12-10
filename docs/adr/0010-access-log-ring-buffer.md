# Access records go through an in-memory ring buffer drained by the selector

Each access record (FR-041) is formatted into a bounded in-memory ring buffer. The selector drains the buffer to the log descriptor (stdout by default) when that descriptor is writable, at most one bounded chunk per loop iteration. The last N records stay queryable through the management protocol (FR-043). One record is written when a session ends, and one for each failed authentication (FR-042).

Session code never calls `write()` on the log, so a slow sink cannot stall a session mid-handshake or mid-relay. One limit remains: a regular file always polls as writable and ignores `O_NONBLOCK`, so a drain to a file can still wait on the disk. Writes land in the page cache and are small and bounded, which keeps that wait short; an operator who needs a strict guarantee points the log at a pipe (`./socks5d | tee access.log`), which is truly non-blocking. The report lists this as a known limitation.

## Record format

One line per record, space-separated, fields in a fixed order, unknown values as `-`:

```
2026-12-04T15:02:11Z alice 192.0.2.7:51544 example.org:443 93.184.215.14:443 0x00 1532 48211 2.413
```

The fields are the UTC session start timestamp (`YYYY-MM-DDThh:mm:ssZ`), username, client address, requested destination, connected address, outcome, bytes client→destination, bytes destination→client, and duration in seconds to three decimal places. Addresses are written as `a.b.c.d:port`, `[addr]:port` for IPv6, or `name:port` for a requested domain.

The outcome is the reply code (`0x00`–`0x08`), `-` when the session ended without a reply, or `auth-fail` for a failed authentication. A failed authentication uses its own start timestamp and a zero duration.

Bytes outside `0x21`–`0x7E` in the username or requested domain are escaped as `\xHH` with uppercase hex digits (NFR-013). If the escaped username or domain exceeds 255 bytes, it is cut at an escape boundary to at most 253 bytes and ends in `..`. The domain port is appended after the escaped name. Each record ends in LF and is bounded by 1024 bytes.

## Overflow policy

Both logs use bounded memory and a selector-driven drain. Their retention
rules follow what each buffer stores.

- The **access log** retains the newest records for the management `LOG`
  command (FR-043). When a new record displaces the oldest undrained ring
  record, the access log advances its drain cursor and increments
  `log_dropped`. The drain copies complete records into a separate bounded
  chunk. A partial write resumes from that copy even if an append reuses a
  ring slot.
- The **operational log** on stderr is a byte queue with no history query
  (NFR-021). It drops an incoming line when it cannot enqueue the whole line.
  Preserving the queued bytes lets the drain finish a partially written line
  in order. The next accepted line is preceded by a drop-count notice, and
  both must fit before either is enqueued (0002 criterion 26).

## Considered options

- **`fprintf` to a file from session code.** Simplest, but blocking.
- **syslog.** Standard, but `syslog()` may block on the socket and is configured outside the project.
- **A dedicated logging thread.** Avoids blocking, but adds a second thread type and shared state beyond the resolver pool (NFR-001).

## Consequences

- Because stdout is the default sink, `./socks5d > access.log` works, and the lab tails it live (ADR-0016).
