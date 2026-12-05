# Dissectors tap relay bytes on the read path, behind a fixed interface

A dissector (FR-060) sees relay bytes right after they are read into a session buffer, before they are written to the other side. The relay calls `feed(state, direction, bytes, len)` with what it just read, in both directions. A dissector is chosen once, when the session enters `RELAY`, by destination port (110 for POP3 in D2), and only when dissectors are enabled (`-N` and the runtime setting, FR-061).

```c
struct dissector {
    const char *name;
    bool (*matches)(const struct sockaddr *dest);
    void *(*init)(void);                       /* bounded per-session state */
    void (*feed)(void *state, enum relay_dir dir, const uint8_t *bytes, size_t len,
                 struct credential_sink *sink);
    void (*destroy)(void *state);
};
```

`feed` never does I/O, never blocks and runs in time linear in `len`. Its per-session state is fixed-size (a line buffer of at most 512 bytes for POP3). It reports credentials to a sink owned by `access/`, which stores credential records in a bounded ring next to the access log.

D1 ships the interface, the registry with no dissectors, and the relay hook. D2 adds the POP3 dissector without touching the relay.

## Considered options

- **Tap on the write path.** Sees the same bytes, but a partial write would make the tap see some bytes twice or need its own bookkeeping.
- **Content sniffing to choose a dissector.** Finds POP3 on non-standard ports, but needs buffering before the choice and more code than D2 needs. Matching by port is enough for "at least POP3".

## Consequences

- When dissectors are off, the hook is one branch per read.
- Changing the setting affects sessions that enter `RELAY` afterwards, not sessions already relaying.
