# Non-functional requirements

Conventions in [README.md](README.md). Terms in **bold** are defined in [GLOSSARY.md](../../GLOSSARY.md).

## I/O model and performance

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-001 | All sockets MUST be non-blocking and multiplexed by a single event loop (the selector). The only threads allowed are the bounded resolver pool workers. | §2.2, ADR-0003, ADR-0004 | statement | D1 |
| NFR-002 | The selector MUST NOT limit the number or value of file descriptors below the process limit (`RLIMIT_NOFILE`). | ADR-0003 | team | D1 |
| NFR-003 | Data MUST stream through fixed-size per-**session** buffers; no component may hold a whole message or stream in memory. Parsers MUST accept input split at any byte boundary. | §2.3 | statement | D1 |
| NFR-004 | The report MUST include stress-test results answering at least: the maximum number of simultaneous **sessions** supported, and how throughput degrades as **sessions** grow. | §2.3 | statement | D1 |
| NFR-005 | *(team)* Stress tests MUST be reproducible from `tools/` with the parameters and environment recorded next to the results in `docs/report/stress/`. | §2.3, ADR-0016 | team | D1 |
| NFR-025 | *(team)* A stress load step passes only with zero connect, reply or authentication failures, zero unexpected closes, handshake p99 ≤ 1 s and echo p99 ≤ 100 ms. Steps are held 30 s, and the reported maximum is confirmed with a 60 s hold. Every load point also has a run without the proxy, and a point counts only if the load generator is not the bottleneck. Runs default to one host with pinned cores. | Research #6 | team | D1 |
| NFR-006 | One slow, idle or malicious peer MUST NOT delay any other **session** or **management session**. | §2.3 | team | D1 |
| NFR-007 | Every read and write MUST handle partial transfers: resume from where it stopped, keep unwritten data buffered, and stop reading a side whose peer cannot accept more (backpressure). | §3 | statement | D1 |

## Limits and timeouts

All values are **settings**: defaults below, overridable from the command line once the arguments document allows it (BR-010), and changeable at runtime (FR-031).

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-008 | The **proxy** MUST enforce these timeouts. Handshake (from accept to **reply**): 10 s. Each **connection attempt**: 5 s. Name resolution: 5 s. **Relay** idle (no bytes either way): 300 s. **Management session** idle: 300 s. | §2.3 | team | D1 |
| NFR-009 | The **proxy** MUST enforce a max-clients limit (default 1000). Above it, a new connection is accepted and closed at once. At startup the **proxy** SHOULD raise the soft `RLIMIT_NOFILE` to cover the limit and MUST warn when it cannot. | §2.3 | team | D1 |
| NFR-010 | When `accept` fails for lack of descriptors (`EMFILE`, `ENFILE`), the **proxy** MUST pause accepting until a descriptor is freed instead of spinning. | §2.3 | team | D1 |
| NFR-024 | The I/O buffer size MUST default to 4 KiB per direction per **session**. | §2.3 | team | D1 |
| NFR-012 | The resolver pool MUST have a bounded number of workers and a bounded queue; a **request** that cannot be queued is answered with reply `0x01`. | ADR-0004 | team | D1 |

## Security

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-011 | Security baseline, detailed in ADR-0007 and ADR-0008: authentication required by default; the **management protocol** bound to loopback by default, with a startup warning when bound elsewhere and when no-auth is active on a non-loopback address; passwords stored as salted SHA-256 and compared in constant time; passwords never logged, listed or echoed. | — | team | D1 |
| NFR-013 | Every input from the network or command line MUST be validated at the boundary: lengths, ranges and character sets. Usernames are restricted to printable ASCII without spaces, `:` or control characters, so they cannot inject into **access records** or **management protocol** replies. | — | team | D1 |
| NFR-014 | After a configurable number of failed admin **authentications** (default 3) a **management session** MUST be closed, and further attempts from the same address SHOULD be delayed. Failures are counted in a **metric**. | ADR-0007 | team | D1 |
| NFR-015 | **Management sessions** and **sessions** MUST share no buffers or per-connection state. | ADR-0007 | team | D1 |

## Robustness and quality

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-016 | The **proxy** MUST run clean under AddressSanitizer, UndefinedBehaviorSanitizer and valgrind (no leaks, no invalid accesses) through the unit, conformance and stress-smoke suites. | — | team | D1 |
| NFR-017 | Every resource (descriptor, buffer, resolver job) MUST be released exactly once on every path, including client disconnects during name resolution. | ADR-0004 | team | D1 |
| NFR-018 | CI MUST build with `-std=c11 -pedantic -Wall -Wextra -Werror` and run unit tests, sanitizers, static analysis, format check, conformance tests and a 500-**session** stress smoke on every PR. | ADR-0015 | team | D1 |

## Usability and operability

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-019 | Both programs MUST follow IEEE Std 1003.1-2008 §12 Utility Conventions for options and arguments. | §2.4 | statement | D1 |
| NFR-020 | The **proxy** and the **management client** MUST handle command-line options uniformly (same letter, same meaning, e.g. `-P <port>` for the **management protocol** port). The exact option set is defined by a course-staff document (BR-010). | §2.7 | statement | D1 |
| NFR-021 | The **proxy** MUST log operational events to stderr with levels (`error`, `warn`, `info`, `debug`), separate from the **access log**. | — | team | D1 |
| NFR-022 | The build MUST offer the profiles `release`, `debug`, `asan`, `tsan` and `profile`, and the repository MUST provide the Docker Compose **lab** (ADR-0016). | — | team | D1 |

## Portability

| ID | Requirement | Source | Origin | Delivery |
|---|---|---|---|---|
| NFR-023 | Linux x86_64 is the reference platform for grading, benchmarks and CI; the code MUST also build and pass tests on macOS (development). | ADR-0011 | team | D1 |
