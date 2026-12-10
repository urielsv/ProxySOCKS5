# One non-recursive Makefile with build profiles

A single `Makefile` at the root builds everything (C-002). Sources are discovered per program from directories (`src/common/*.c`, `src/core/*.c`, `src/server/*/*.c`, `src/client/*.c` except `main.c`, and `tests/**/*_test.c`), so adding a file does not mean editing the Makefile. Objects go to `build/<profile>/` with generated dependency files (`-MMD -MP`), and binaries to `bin/` (`socks5d` and `socks5ctl`). `PROFILE` picks the flags from ADR-0016 and defaults to `release`; `make debug`, `make asan` and the other profile targets are shortcuts. The default target also runs `tools/agents/ensure-git-hooks.sh` (ADR-0015).

| Target | Does |
|---|---|
| `all` (default) | Build both programs in `PROFILE` |
| `test` | Build and run the `check` unit tests |
| `release`, `debug`, `profile` | Build both programs with that profile |
| `asan`, `tsan` | Build both programs with that profile and run the unit tests |
| `lint` | `cppcheck` and `clang-tidy` |
| `format`, `format-check` | `clang-format` in place, or verify |
| `conformance` | Start the proxy and mocks, run `tools/conformance/` |
| `stress-smoke` | 500 sessions for 30 s (CI) |
| `report` | Render `docs/report/report.pdf` and write `report.stamp` |
| `lab`, `lab-down`, `lab-tmux` | The Docker Compose lab (ADR-0016) |
| `diagrams` | Verify diagram sources and export SVG, PNG and the hash stamp |
| `dist` | The delivery tarball check (ADR-0013) |
| `clean` | Remove `build/` and `bin/` |

`check` is found with `pkg-config check` (Linux: `apt install check`; macOS: `brew install check`). Only test binaries link it.

## Considered options

- **Recursive make per directory.** Each sub-make sees only part of the dependency graph, so builds are slower and dependency bugs hide.
- **CMake or Meson.** Better tooling, but the statement asks for `make`, and a generator would be one more thing for the graders to install.

## Consequences

- Each profile has its own object directory, so switching profiles never mixes objects.
- Warnings are errors in every profile: `-std=c11 -pedantic -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L`.
