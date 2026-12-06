# ProxySOCKS5

A SOCKSv5 proxy server ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928), [RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)) in C11, with its own management protocol and client. Built for *Protocolos de Comunicación*, ITBA, 2026/2.

> **Status:** the build skeleton is in place. `make` produces `bin/socks5d` and `bin/socks5ctl`; both are stubs that exit 0 until the proxy and the management client land. The report and the stress tools are still to come. The sections marked *(pending)* fill in as they do (BR-004).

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
| Source code | `src/` |
| Development tools (stress, mocks, lab, profiling) | `tools/` |

## Building

Prerequisites: a C11 compiler and GNU make. Unit tests also need `pkg-config` and the `check` library (C-003). `check` is linked only into test binaries, never into `bin/socks5d` or `bin/socks5ctl`.

Ubuntu:

```sh
sudo apt-get install build-essential pkg-config check libsubunit-dev
```

macOS:

```sh
brew install pkg-config check
```

`make` at the repository root builds both programs with `PROFILE=release` (C-002). Other profiles: `make debug`, `make asan`, `make tsan`, `make profile` ([ADR-0016](docs/adr/0016-docker-compose-lab.md)). `make asan` and `make tsan` also run the unit tests.

`make test` builds and runs the unit tests for the current profile. `make clean` removes `build/` and `bin/`.

Objects and the per-profile binaries go to `build/<profile>/`. `bin/socks5d` and `bin/socks5ctl` are copies of whichever profile was built last. The two programs exit 0; the proxy behaviour is not in this tree yet.

## Running *(pending)*

Command-line options follow the course staff's arguments document (BR-010), not yet published.

## Contributing

1. Git hooks in `.githooks/` enable themselves: Kiro and Claude Code run `tools/agents/ensure-git-hooks.sh` at session start, and `make` runs it too. Without either, run `sh tools/agents/ensure-git-hooks.sh` once.
2. Read [`AGENTS.md`](AGENTS.md): the constitution, engineering rules and workflow. It applies to humans and agents alike.
3. Branch as `<type>/<slug>`, commit with [Conventional Commits](https://www.conventionalcommits.org/), and open a PR into `main`. Nobody pushes to `main` ([ADR-0015](docs/adr/0015-pr-only-conventional-commits.md)).

### Agents

Kiro, Claude Code and Codex all read `AGENTS.md` and share the skills in `.agents/skills/` (Matt Pocock's skills plus the project's `nio-review`), pinned in `skills-lock.json`. `.kiro/skills/` and `.claude/skills/` are symlinks, so on Windows work inside WSL. Update skills with `npx skills@latest update` in a PR. Agent hooks in `.kiro/hooks/` and `.claude/settings.json` block pushes to `main` and destructive git commands.

## License

[MIT](LICENSE). The course material in `reference/course-material/` belongs to its authors and is not covered by this license.
