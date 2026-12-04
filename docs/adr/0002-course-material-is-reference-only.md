# Course material is reference only; our code is a rewritten, attributed derivative

The files handed out by the course staff (statement, patch series, examples, `args.c`) are kept byte-for-byte in `reference/course-material/` and are never built, linked or edited. Our modules in `src/` are rewritten in English from them, fix their known limitations and edge cases, and carry an attribution header naming the original file and author, as §2.8 requires for course code.

Keeping pristine originals lets anyone diff our version against the source and shows the graders exactly what we improved. Building the originals directly would lock in their limitations and their Spanish identifiers and comments.

## Known limitations of the originals that our versions fix

| Original | Limitation | Fixed by |
|---|---|---|
| `selector.c` | `pselect()` with `fd_set`: undefined behaviour for descriptors ≥ `FD_SETSIZE` (1024) | ADR-0003 |
| `selector.c` | One detached thread per name resolution, woken by signal; races with client disconnects | ADR-0004 |
| `args.c` | Placeholder version text ("2025/1 -- Grupo X", "AQUI VA LA LICENCIA"); port error message says 1-65536 but accepts 0 | CLI spec (BR-010) |
| `example/main.c` | IPv4-only passive socket, `listen` backlog 20 | Server spec |
| Patch series | Patch `0002` missing; `tests.h` helpers depend on the `check` library | ADR-0012, staff question |

## Consequences

- Every derived file starts with a header such as: `Derived from reference/course-material/parches/0007-selector.c… by Juan F. Codagnone; rewritten and extended by the ProxySOCKS5 team.`
- Our MIT license (`LICENSE`) covers our code and states that the course material is not covered by it. Whether the course code may be relicensed is a staff question (`docs/staff-questions.md`).
