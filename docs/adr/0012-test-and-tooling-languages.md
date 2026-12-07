# Unit tests in C with check; development tools in Go and Python

Unit tests are C, written with the `check` library that the course material's tests already use, and live in `tests/`, mirroring `src/` (`tests/core/selector_test.c` for `src/core/selector.c`). Development tools live in `tools/` and never ship in the graded binaries:

- **Go** for the load generator, the stress harness and the mock services: mock destinations (echo, sink, slow responder, connection resetter) and a mock DNS server that resolves one name to several addresses, some of them dead (exercises FR-006). Goroutines make tens of thousands of concurrent connections cheap.
- **Python with pytest** for protocol conformance tests that send raw bytes: malformed handshakes, every reply code, byte-by-byte delivery and partial writes.

## Considered options

- **Everything in C.** One language, but a load generator and a DNS mock in C are slow to write and themselves need debugging.
- **Everything in Python.** Fine for conformance, but asyncio struggles to sustain the connection counts the stress tests need.
- **A C test framework other than `check`.** The course material already depends on `check`, so its helpers can be reused.

## Consequences

- `check` is a third-party library, even though only tests link it. Approval is requested on the forum (C-003, `docs/staff-questions.md`), along with whether development tools count as libraries.
- Go code under `tools/` imports only the standard library while staff question 2 is open (C-003). No third-party module is added until the course staff answers it; the histogram the load generator needs is written in-tree for the same reason.
- Contributors need Go, Python 3 and `check` installed, or use the lab container (ADR-0016), which has them all.
