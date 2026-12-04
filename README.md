# ProxySOCKS5

A SOCKSv5 proxy server ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928), [RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)) in C11, with its own management protocol and client. Built for *Protocolos de Comunicación*, ITBA, 2026/2.

> **Status:** design phase. The requirements, decisions and workflow are in place; the source code, Makefile, report and tools land in later PRs. The sections marked *(pending)* fill in as they do (BR-004).

## Materials

| Material | Location |
|---|---|
| Assignment statement (Spanish, untouched) | `reference/course-material/20262-r0.txt` |
| Requirements catalog (FR, NFR, BR, C) | [`docs/requirements/`](docs/requirements/README.md) |
| Architecture decision records | [`docs/adr/`](docs/adr/README.md) |
| Specs | [`docs/specs/`](docs/specs/README.md) |
| Management protocol (RFC-style) | `docs/rfc/` *(pending)* |
| Report (PDF and sources) | `docs/report/` *(pending)* |
| Possible extensions | [`docs/extensions.md`](docs/extensions.md) |
| What we added beyond the statement | [`docs/requirements/extras.md`](docs/requirements/extras.md) |
| Questions for the course staff | [`docs/staff-questions.md`](docs/staff-questions.md) |
| Domain vocabulary | [`GLOSSARY.md`](GLOSSARY.md) |
| Source code | `src/` *(pending)* |
| Development tools (stress, mocks, lab, profiling) | `tools/` |

## Building *(pending)*

`make` at the repository root builds the proxy and the management client into `bin/` (C-002). Build profiles: `release`, `debug`, `asan`, `tsan`, `profile` ([ADR-0016](docs/adr/0016-docker-compose-lab.md)).

## Running *(pending)*

Command-line options follow the course staff's arguments document (BR-010), not yet published.

## Contributing

1. Git hooks in `.githooks/` enable themselves: Kiro and Claude Code run `tools/agents/ensure-git-hooks.sh` at session start, and `make` will too once the Makefile lands. Without either, run `sh tools/agents/ensure-git-hooks.sh` once.
2. Read [`AGENTS.md`](AGENTS.md): the constitution, engineering rules and workflow. It applies to humans and agents alike.
3. Branch as `<type>/<slug>`, commit with [Conventional Commits](https://www.conventionalcommits.org/), and open a PR into `main`. Nobody pushes to `main` ([ADR-0015](docs/adr/0015-pr-only-conventional-commits.md)).

### Agents

Kiro, Claude Code and Codex all read `AGENTS.md` and share the skills in `.agents/skills/` (Matt Pocock's skills plus the project's `nio-review`), pinned in `skills-lock.json`. `.kiro/skills/` and `.claude/skills/` are symlinks, so on Windows work inside WSL. Update skills with `npx skills@latest update` in a PR. Agent hooks in `.kiro/hooks/` and `.claude/settings.json` block pushes to `main` and destructive git commands.

## License

[MIT](LICENSE). The course material in `reference/course-material/` belongs to its authors and is not covered by this license.
