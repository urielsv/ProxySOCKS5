# Linux x86_64 is the reference platform; macOS is supported for development

Grading demos, benchmarks and CI results are taken on Linux x86_64 (`ubuntu-latest` in CI). The code must also build and pass its tests on macOS, where several members develop (NFR-023).

The course staff most likely run the demo on Linux, and the profiling tools we rely on (perf, valgrind, heaptrack) do not run on Apple Silicon. Restricting ourselves to POSIX.1-2008 (C-001) and `poll()` (ADR-0003) keeps a single code path for both.

## Consequences

- CI runs a Linux and a macOS job on every PR (NFR-018); valgrind and the stress smoke run on Linux only.
- Stress numbers in the report are Linux numbers, with the machine described next to them (NFR-005).
- macOS developers get the Linux environment through the Docker Compose lab (ADR-0016).
- Platform differences (for example `SO_NOSIGPIPE` on macOS versus `MSG_NOSIGNAL` on Linux) are hidden in one small module.
