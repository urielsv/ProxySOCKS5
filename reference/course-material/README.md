# Course material (read-only)

Files handed out by the course staff of *Protocolos de Comunicación* (ITBA, 2026/2). They are kept byte-for-byte as received, in Spanish, and are **never built, linked or edited**. See [ADR-0002](../../docs/adr/0002-course-material-is-reference-only.md).

| Path | What it is | Author |
|---|---|---|
| `20262-r0.txt` | Assignment statement, revision 0 (Internet-Draft format). Source of every `§` reference in `docs/requirements/`. | S. Kulesz |
| `parches/0001…0008-*.patch` | `git format-patch` series: `tests.h`, `buffer`, `netutils`, `parser`, `parser_utils`, `selector`, `stm`. Patch `0002` was not provided. | J. F. Codagnone |
| `example/main.c`, `example/socks5nio.c` | Partial SOCKSv5 server example built on the patches above. Depends on headers not provided (`hello.h`, `request.h`, `socks5.h`). | J. F. Codagnone |
| `args/args.c`, `args/args.h` | Command-line parsing example (`getopt_long`). | Course staff |

## How we use it

Our modules under `src/` are rewritten in English from these files and improved: edge cases, error paths, and the limits recorded in the ADRs. Each derived file carries an attribution header naming the original file and author, as NFR §2.8 of the statement requires.

Known issues in the originals that our versions must fix are tracked in [`docs/requirements/`](../../docs/requirements/) and the ADRs, for example the `select()`/`FD_SETSIZE` ceiling ([ADR-0003](../../docs/adr/0003-poll-based-selector.md)) and the thread-per-lookup resolver ([ADR-0004](../../docs/adr/0004-bounded-resolver-pool.md)).
