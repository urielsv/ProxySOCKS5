# 2. Buffer and parser

## The problem

Chapter 1 established that data arrives and leaves in arbitrary pieces. Two questions follow for every **session**:

- Where do the bytes wait between a partial `recv` and the next step, without copying them around and without growing memory? NFR-003 demands fixed-size per-session buffers; NFR-024 sets them to 4 KiB per direction.
- How does a protocol parser make progress when a message is split at any byte, possibly one byte per `recv`? NFR-003 requires parsers that accept input split at any boundary.

`common/buffer` answers the first and `common/parser` the second. Both come from the **course material** (patches 0003 and 0005) and were rewritten after the audit found that their checks disappeared under `NDEBUG` and that the parser read past its class table.

## The buffer

### How it works

A buffer is four pointers into memory the caller owns:

```c
/* src/common/buffer.h */
typedef struct buffer {
    uint8_t *data, *limit, *read, *write;   /* data <= read <= write <= limit */
} buffer;
```

```text
data          read              write          limit
 |  consumed   |  unread bytes   |  free space  |
```

Producers write at `write`; consumers read from `read`. The API hands out the contiguous span so the kernel can copy straight into or out of the buffer (zero copy):

```c
size_t space;
uint8_t *p = buffer_write_ptr(&in, &space);   /* free bytes up to limit */
ssize_t n = recv(fd, p, space, 0);
if (n > 0) {
    buffer_write_adv(&in, (size_t)n);         /* commit what arrived */
}
```

The rules that make it safe (criteria 4 to 9):

- **Advances are checked in every profile.** `buffer_write_adv` and `buffer_read_adv` return `false` and change nothing when asked to move past the span. The course version used `assert`, which vanishes in `release` and `profile` builds because both define `NDEBUG` (ADR-0016); a bad advance then corrupted the pointers silently.
- **`size_t` counts.** A `-1` from `recv` cannot be "advanced" by accident: callers check `n > 0` first, and even an unchecked cast becomes `SIZE_MAX`, which the bounds check rejects.
- **Empty resets.** When the last unread byte is consumed, `buffer_read_adv` moves both pointers back to `data`, so a buffer that keeps up never needs compaction.
- **Compaction is explicit.** Free space *before* `read` is unreachable until `buffer_compact` moves the unread bytes to the front. The buffer never does that on its own, because moving bytes would invalidate any pointer a caller still holds.
- **Byte access is unambiguous.** `buffer_read(b, &out)` returns `false` on empty instead of returning 0, so a real `0x00` byte is never mistaken for "no data". `buffer_write` returns `false` on full instead of dropping the byte.
- **Bad storage is defined.** `buffer_init` with `NULL` or size 0 returns `false` and leaves all four pointers `NULL`, and every later call on that buffer reports zero space.

### Why this design

| Option | Why not |
|---|---|
| A ring buffer | No compaction, but a ring's free space is two spans, so `recv`/`send` need two calls or `readv`/`writev`. The linear buffer with explicit compaction keeps every syscall to one span. |
| Grow on demand (`realloc`) | Unbounded memory per peer, against NFR-003. |
| Copy into a per-message array | Holds a whole message, against NFR-003, and costs a copy. |

Spec 0003's relay compacts after every `send`, so its free space is always one span at the end and `buffer_can_write` is exact.

## The parser engine

### How it works

A parser is a table of states. Each state lists transitions; each transition says which byte it accepts, which state comes next, and which action functions produce events:

```c
/* src/common/parser.h */
struct parser_state_transition {
    int when;          /* a literal byte 0x00..0xFF, PARSER_ANY, or a class mask above PARSER_ANY */
    unsigned dest;
    void (*act1)(struct parser_event *ret, uint8_t c);   /* required */
    void (*act2)(struct parser_event *ret, uint8_t c);   /* optional second event */
};
```

`parser_feed(p, c)` consumes exactly one byte and returns the events it produced:

```c
/* src/common/parser.c */
const struct parser_event *parser_feed(struct parser *p, uint8_t c) {
    p->e1 = (struct parser_event){0};
    p->e2 = (struct parser_event){0};
    const struct parser_state_transition *transitions = p->def->states[p->state];
    const size_t count = p->def->states_n[p->state];
    const unsigned classes = p->classes[c];
    for (size_t i = 0; i < count; i++) {
        if (transition_matches(transitions[i].when, c, classes)) {
            ...                       /* run act1, maybe act2, move to dest */
            return &p->e1;
        }
    }
    p->e1.type = PARSER_EVENT_NO_MATCH;   /* state unchanged */
    return &p->e1;
}
```

Because the whole position lives in `p->state`, feeding a message whole, byte by byte or in random splits gives the same event sequence (criterion 14). That is exactly the NFR-003 property.

What changed from the course engine:

- **The class table has 256 entries.** The course table had 255, so byte `0xFF` read past it (audit parser #2). `parser_no_classes()` returns a shared all-zero table for parsers that use no classes.
- **An explicit no-match event.** When no transition matches, `parser_feed` returns `PARSER_EVENT_NO_MATCH` with `n = 0` and `next = NULL`, and both event slots are cleared first. The course engine returned the previous byte's event again.
- **`PARSER_ANY` is an enum constant** (`1 << 8`), so it works in static initialisers. Class masks must use only bits above it, so a mask can never be confused with a literal byte.
- **Embeddable, no heap.** `struct parser` lives inside its owner (criterion 13); the course version allocated one per parser.
- **Validated once.** `parser_definition_valid` rejects out-of-range states, a missing `act1` and malformed masks. Definitions are static tables, so it runs once in each protocol module's unit test; `parser_init` also asserts it, which only debug builds check.

### Why this design

Table-driven parsing keeps protocol grammar in data that a test can enumerate. Spec 0003 decided *not* to use it for the three SOCKS5 messages: they are length-prefixed, and a counter-driven `switch` per byte is shorter and as split-safe. The engine stays for keyword matching, the POP3 **dissector** in the second **delivery** (FR-060) and the management protocol. Both approaches keep the byte-at-a-time property.

## Neighbours in `common/`

Two small modules complete the layer. They hold no state and never block.

- **`common/netutil`** formats addresses for **access records** as `a.b.c.d:port`, `[v6]:port` or `-` (FR-041). `netutil_sockaddr_format` returns the full length like `snprintf`, so `ret >= size` means truncated; it fixes the course `sockaddr_to_human`, whose `strncat` overflowed by one byte. `netutil_parse_ip` recognises IP literals without the resolver (FR-016) and rejects IPv6 zone suffixes (`fe80::1%en0`) on every platform, because macOS `inet_pton` accepts them and may look up the interface. It is also the only file that defines `_DARWIN_C_SOURCE`, for `SO_NOSIGPIPE` (ADR-0011).
- **`common/cli`** validates option values parsed with POSIX `getopt` (NFR-019), shared by both programs so the same option means the same thing (NFR-020). `cli_parse_port` checks every byte is a digit before `strtoul`, so `" 1"`, `"+1"` and `"0"` fail and a stale `errno` cannot reject a good value. `cli_parse_credentials` copies `user:pass` into fixed fields without writing into `argv`. No function prints or calls `exit`; each returns a `cli_status` (criterion 22).

## Pitfalls

- **Holding a span pointer across `buffer_compact`.** Compaction moves the bytes; re-fetch the pointer afterwards.
- **Never compacting.** A buffer whose reader lags but never empties ends with `buffer_can_write` false while most of it is free. The writer stops reading from its peer and the relay stalls.
- **Keeping the event pointer.** `parser_feed` reuses `e1`/`e2` on the next call. Copy what you need before feeding the next byte.
- **Transition order.** The first matching transition wins. Put literals before `PARSER_ANY` in a state.
- **Trusting `assert` for input checks.** `release` and `profile` define `NDEBUG` (ADR-0016). Anything a peer can influence needs a real check.

## Try it

- `tests/common/buffer_test.c`: `advance_rejects_counts_past_the_available_span` (runs the same way in every profile), `full_and_empty_are_distinct_from_a_zero_byte`, `compaction_preserves_unread_bytes_and_reclaims_space`, `invalid_storage_clears_all_pointers`.
- `tests/common/parser_test.c`: `all_bytes_use_the_full_class_table` (run it under `make asan` to see why 256 entries matter), `no_match_clears_the_previous_event_and_keeps_the_state`, `events_are_independent_of_chunk_boundaries`.
- `tests/common/netutil_test.c`: `format_preserves_length_and_terminates_at_every_size` tries every buffer size from 0 to full length + 1.
- `tests/common/cli_test.c`: `port_requires_decimal_digits_within_the_port_range`.

Next: [3. The selector](03-selector.md).
