# The management client uses the same non-blocking selector as the proxy

The management client's socket I/O runs on the selector from `src/core/`, shared with the proxy through the build. Connecting, sending commands and reading replies are subscriptions, never blocking calls. Watch mode is a selector deadline that re-sends `METRICS` (FR-054, FR-055).

The grading condition on non-blocking I/O (§3) is written about "the system", not only the server. A client that makes one connection could correctly use blocking I/O with a timeout, but if a grader applies the rule to the client, the whole assignment fails. Reusing the selector costs little because it already exists and is tested.

## Considered options

- **Blocking I/O with `SO_RCVTIMEO`.** About a day less work, at the risk of failing the grading condition.

## Consequences

- The selector, buffer and parser modules are linked into both programs, so `core/` and `common/` are built as one static archive.
- The client reads its own commands from argv, not stdin, so it has no terminal input to multiplex; watch mode ends on `SIGINT`.
- The resolver pool lives in `core/` but the client never starts it: the client accepts only numeric management addresses (`AI_NUMERICHOST`, which never blocks), as the default `127.0.0.1` already is.
