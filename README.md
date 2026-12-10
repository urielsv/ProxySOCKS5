# ProxySOCKS5

A SOCKSv5 proxy server ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928), [RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)) in C11, with its own management protocol and client. Built for *Protocolos de Comunicación*, ITBA, 2026/2.

> **Status:** `make` builds the SOCKS5 server and the one-shot management client. The server supports CONNECT to IP addresses and S5MP management. DNS, client watch mode, the report and stress tools are still to come (BR-004).

## Materials

| Material | Location |
|---|---|
| Assignment statement (Spanish, untouched) | `reference/course-material/20262-r0.txt` |
| Requirements catalog (FR, NFR, BR, C) | [`docs/requirements/`](docs/requirements/README.md) |
| Architecture decision records | [`docs/adr/`](docs/adr/README.md) |
| Specs | [`docs/specs/`](docs/specs/README.md) |
| Management protocol (RFC-style draft) | [`docs/rfc/s5mp-v1.md`](docs/rfc/s5mp-v1.md) |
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

`make test` builds and runs the unit tests for the current profile; `make test PROFILE=debug WRAPPER="valgrind --error-exitcode=99 --leak-check=full"` runs each test binary under valgrind (Linux). `make clean` removes `build/` and `bin/`.

`make format` rewrites `src/` and `tests/` with `.clang-format`; `make format-check` lists the files that differ and fails. `make lint` runs the attribution check, `cppcheck` and `clang-tidy` (checks in `.clang-tidy`). CI pins LLVM 18, so pass `CLANG_FORMAT=clang-format-18` and `CLANG_TIDY=clang-tidy-18` when your default version differs.

Objects and the per-profile binaries go to `build/<profile>/`. `bin/socks5d` and `bin/socks5ctl` are copies of whichever profile was built last.

## Running

Start the server with a bootstrap administrator, then use `socks5ctl` from another terminal (FR-053, FR-055, NFR-019, NFR-020).

```sh
bin/socks5d -a admin:example-password
```

```sh
export S5MP_USER=admin S5MP_PASS=example-password
bin/socks5ctl METRICS
bin/socks5ctl USERS
bin/socks5ctl GET max-clients
bin/socks5ctl SET max-clients 256
```

The client connects to `127.0.0.1:8080` by default. `-L` accepts a numeric IPv4 or IPv6 address, `-P` chooses a port and `-u user:pass` overrides the environment credentials. `-h` shows usage and `-v` shows the version. Each invocation authenticates, executes one command and closes the connection. Multiline replies stream to stdout with dot-stuffing removed. Errors go to stderr. Exit codes are 0 for success, 1 for a server error, 2 for invalid arguments and 3 for a connection or protocol failure. Each network step has a 10-second timeout. Watch mode belongs to 0005/T9.

Option letters follow the course staff's arguments document (BR-010).

## Delivery

Run `make dist` from a clean, full-history checkout to build and verify the
source and binary archives. See the [release checklist](tools/dist/README.md)
for prerequisites, checksums and publication steps.

## Contributing

1. Git hooks in `.githooks/` enable themselves: Kiro and Claude Code run `tools/agents/ensure-git-hooks.sh` at session start, and `make` runs it too. Without either, run `sh tools/agents/ensure-git-hooks.sh` once.
2. Read [`AGENTS.md`](AGENTS.md): the constitution, engineering rules and workflow. It applies to humans and agents alike.
3. Branch as `<type>/<slug>`, commit with [Conventional Commits](https://www.conventionalcommits.org/), and open a PR into `main`. Nobody pushes to `main` ([ADR-0015](docs/adr/0015-pr-only-conventional-commits.md)).

### Agents

Kiro, Claude Code and Codex all read `AGENTS.md` and share the skills in `.agents/skills/` (Matt Pocock's skills plus the project's `nio-review`), pinned in `skills-lock.json`. `.kiro/skills/` and `.claude/skills/` are symlinks, so on Windows work inside WSL. Update skills with `npx skills@latest update` in a PR. Agent hooks in `.kiro/hooks/` and `.claude/settings.json` block pushes to `main` and destructive git commands.

## License

[MIT](LICENSE). The course material in `reference/course-material/` belongs to its authors and is not covered by this license.
