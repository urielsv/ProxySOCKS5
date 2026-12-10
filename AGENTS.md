# AGENTS.md

A SOCKSv5 proxy server (RFC 1928, RFC 1929) in C11 with a management protocol and client, built for the ITBA *Protocolos de Comunicación* 2026/2 assignment. This file is the single source of agent rules; `CLAUDE.md` and `.kiro/steering/` only point here.

## Constitution

Every spec, ticket and change respects these. A change that cannot is escalated to a human with an ADR proposal.

1. **The statement wins.** `reference/course-material/20262-r0.txt` is binding; `docs/requirements/` is its English, traceable form. Cite requirement IDs (`FR-xxx`, `NFR-xxx`, `BR-xxx`, `C-xxx`) in specs, tickets, PRs and tests.
2. **Non-blocking, always.** Every socket read, write, connect and accept goes through the selector by subscription. Partial reads and writes are the normal case. Breaking this fails the whole assignment (`C-005`, `NFR-007`).
3. **C11 + POSIX.1-2008.** `-std=c11 -pedantic`, `_POSIX_C_SOURCE 200809L`, built with `make`. Third-party code needs course-staff approval first (`C-003`).
4. **Secure by default.** Auth required, management on loopback, passwords hashed, inputs validated at every trust boundary, no secrets in logs (`NFR-011`, ADR-0007, ADR-0008).
5. **English everywhere**, except the untouched files in `reference/course-material/` and the report in `docs/report/`, which is in Spanish (ADR-0024).
6. **Decisions are written down.** Trade-offs go in `docs/adr/`; anything beyond the statement is tagged `origin: team` in `docs/requirements/`; deferred ideas go in `docs/extensions.md`.

## Where things live

| Need | Location |
|---|---|
| Requirements catalog | `docs/requirements/` (start at its `README.md`) |
| Decisions and their rationale | `docs/adr/` |
| Specs (requirements → design → tasks) | `docs/specs/NNNN-slug/`, template in `docs/specs/README.md` |
| Our protocol definitions (management) | `docs/rfc/` |
| How the event-loop core works and why (guide for contributors) | `docs/guide/` |
| Deferred ideas, report §5 | `docs/extensions.md` |
| Report sources (PDF committed) | `docs/report/` |
| Diagrams (`diagram-design` skill: HTML+SVG source, exported SVG/PNG for the report) | `docs/diagrams/` |
| Domain vocabulary | `GLOSSARY.md` |
| Course originals (never build or edit) | `reference/course-material/` |
| Dev tools: stress, mocks, lab, profiling | `tools/` |

## Workflow

Spec-driven development with the skills in `.agents/skills/`:

1. Shape the work: `/grill-with-docs` (or `/wayfinder` for multi-session areas).
2. Write it down: `/to-spec` into `docs/specs/`, then `/to-tickets` onto GitHub Issues.
3. Build it: `/implement` with `/tdd` at the agreed seams; `/code-review` and the project skill `nio-review` before the PR.
4. Ship it: a PR into `main` written with `/pr`.

## Engineering rules

- **One module, one job.** A `.c`/`.h` pair per module; public symbols carry the module prefix (`selector_`, `socks5_`, `mgmt_`); everything else is `static`.
- **Depend on small interfaces.** Handlers and backends are structs of function pointers (the `fd_handler` pattern); callers never reach into another module's internals.
- **DRY with judgment.** Extract on the second real use, not in anticipation. No speculative parameters, dead code, commented-out code or placeholder TODOs.
- **Every error path handled.** Check every return value; `EINTR`, `EAGAIN`/`EWOULDBLOCK` and `EINPROGRESS` are expected states. Resources released exactly once, on every path.
- **Bounded memory.** Fixed-size buffers per session, never a whole message in memory; limits come from configuration.
- **Tests at the seams.** Unit tests with `check` in `tests/`, mirroring `src/` (`tests/core/selector_test.c`); protocol edge cases in `tools/conformance/`. Bug fixes start with a red test.
- **Format with `.clang-format`**; `snake_case`; comments explain why, in one line where possible.
- **Derived code keeps attribution**: a header naming the original file in `reference/course-material/` and its author.

## Git and pull requests

- Never commit to `main`. Branch as `<type>/<slug>` and open a PR; PRs are squash-merged, so the PR title is the final commit.
- [Conventional Commits](https://www.conventionalcommits.org/) for commits and PR titles. Types: `feat fix docs refactor perf test build ci chore revert`. Scopes: `server socks auth mgmt client selector parser resolver log metrics tools docs adr agents ci build report`.
- Git hooks in `.githooks/` are enabled automatically by `tools/agents/ensure-git-hooks.sh`, which agent session-start hooks run (and `make`, once the Makefile exists).

## Agent skills

### Issue tracker

Tickets live in GitHub Issues on `urielsv/ProxySOCKS5`; specs live in the repo and tickets link to them. See `docs/agents/issue-tracker.md`.

### Triage labels

Default vocabulary: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context: `GLOSSARY.md` and `docs/adr/` at the root. See `docs/agents/domain.md`.
