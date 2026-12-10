# ProxySOCKS5

A SOCKSv5 proxy server ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928), [RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)) in C11, with its own management protocol and client. Built for *Protocolos de Comunicación*, ITBA, 2026/2.

## Materials

| Material | Location |
|---|---|
| Course material and assignment statement | [`reference/course-material/`](reference/course-material/), [assignment](reference/course-material/20262-r0.txt) |
| Requirements catalog (FR, NFR, BR, C) | [`docs/requirements/`](docs/requirements/README.md) |
| Architecture decision records | [`docs/adr/`](docs/adr/README.md) |
| Specs | [`docs/specs/`](docs/specs/README.md) |
| Management protocol (S5MP/1) | [`docs/rfc/s5mp-v1.md`](docs/rfc/s5mp-v1.md) |
| Report (PDF and sources) | [PDF](docs/report/report.pdf), [`docs/report/`](docs/report/) |
| Diagrams | [`docs/diagrams/`](docs/diagrams/), [exports](docs/diagrams/export/) |
| Stress results | [`docs/report/stress/`](docs/report/stress/) |
| Possible extensions | [`docs/extensions.md`](docs/extensions.md) |
| What we added beyond the statement | [`docs/requirements/extras.md`](docs/requirements/extras.md) |
| Questions for the course staff | [`docs/staff-questions.md`](docs/staff-questions.md) |
| Domain vocabulary | [`GLOSSARY.md`](GLOSSARY.md) |
| Source code | [`src/`](src/) |
| Build files | [`Makefile`](Makefile), [`Dockerfile`](Dockerfile), [`compose.yaml`](compose.yaml) |
| Development tools (stress, mocks, lab, profiling) | `tools/` |

## Building

Prerequisites: a C11 compiler and GNU make. Unit tests also need `pkg-config` and the `check` library (C-003). `check` is linked only into test binaries, never into `bin/socks5d` or `bin/socks5ctl`.

On Ubuntu, install the build and test prerequisites. Python 3 runs the delivery validator.

```sh
sudo apt-get update
sudo apt-get install build-essential pkg-config check libsubunit-dev python3
```

On macOS, install the command-line tools and the build and test prerequisites.

```sh
xcode-select --install
brew install pkg-config check python
```

`make` at the repository root builds both programs with `PROFILE=release` (C-002). Other profiles: `make debug`, `make asan`, `make tsan`, `make profile` ([ADR-0016](docs/adr/0016-docker-compose-lab.md)). `make asan` and `make tsan` also run the unit tests.

`make test` builds and runs the unit tests for the current profile; `make test PROFILE=debug WRAPPER="valgrind --error-exitcode=99 --leak-check=full"` runs each test binary under valgrind (Linux). `make clean` removes `build/` and `bin/`.

`make format` rewrites `src/` and `tests/` with `.clang-format`; `make format-check` lists the files that differ and fails. `make lint` runs the attribution check, `cppcheck` and `clang-tidy` (checks in `.clang-tidy`). CI pins LLVM 18, so pass `CLANG_FORMAT=clang-format-18` and `CLANG_TIDY=clang-tidy-18` when your default version differs.

To regenerate the diagram exports, install Playwright and Chromium in a virtual environment. On Ubuntu,
install `python3-venv` first. To
regenerate the PDF, use Docker or install the pinned report tools as described
in the [report tool guide](tools/report/README.md).

```sh
python3 -m venv .venv
. .venv/bin/activate
python3 -m pip install playwright
python3 -m playwright install chromium
make diagrams
make report
```

## Build artifacts

| Path | Contents |
|---|---|
| `bin/` | Copies of `socks5d` and `socks5ctl` from the most recently built profile. |
| `build/<profile>/` | Per-profile objects, dependencies, binaries and test outputs. |
| `dist/` | Verified source and platform binary archives with SHA-256 files. |
| `docs/report/report.pdf` | The rendered project report, tracked with its input and output hash stamp. |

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

The client connects to `127.0.0.1:8080` by default. `-L` accepts a numeric IPv4 or IPv6 address, `-P` chooses a port and `-u user:pass` overrides the environment credentials. `-h` shows usage and `-v` shows the version. In command mode the client authenticates, executes one command and closes the connection. Multiline replies stream to stdout with dot-stuffing removed. Errors go to stderr. Exit codes are 0 for success, 1 for a server error, 2 for invalid arguments and 3 for a connection or protocol failure. Each network step has a 10-second timeout. Run `bin/socks5ctl -w 2` to display metrics every two seconds until interrupted.

The server requires SOCKS username and password authentication by default.
Seed a SOCKS account with `-u NAME:PASS` and an administrator with `-a NAME:PASS`.
SOCKS listens on port 1080 by default. Management binds to loopback on port
8080 by default. Option letters follow the course staff's arguments document
(BR-010).

<!-- usage: socks5d -->
```text
Usage: socks5d [OPTION]...
  -h             Show this help
  -v             Show the server version
  -l ADDRESS     Numeric SOCKS listen address
  -p PORT        SOCKS port (default 1080)
  -L ADDRESS     Numeric management listen address (default 127.0.0.1)
  -P PORT        Management port (default 8080)
  -u NAME:PASS   Seed a SOCKS user
  -a NAME:PASS   Seed an administrator
  -N             Disable dissectors
```
<!-- /usage -->

<!-- usage: socks5ctl -->
```text
Usage: socks5ctl [-L address] [-P port] [-u user:pass] [-w seconds] [command [arg...]]
  -h             Show this help
  -v             Show version
  -L address     Numeric management address (default 127.0.0.1)
  -P port        Management port, 1..65535 (default 8080)
  -u user:pass   Administrator credentials, overriding S5MP_USER/S5MP_PASS
  -w seconds     Print METRICS every 1..3600 seconds until SIGINT
Commands: HELP, QUIT, METRICS [USERS], USERS, USER ADD/DEL/PASSWD/ROLE,
          SETTINGS, GET, SET, LOG [count], CREDS [count]
Exit codes: 0 success, 1 server error, 2 usage error, 3 connection/protocol error
```
<!-- /usage -->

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
