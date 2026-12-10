# Architecture decision records

Why the project is shaped the way it is. Format and the bar for writing one: `.agents/skills/domain-modeling/ADR-FORMAT.md`. A superseding ADR lists the old approach under "Considered options" and the old file is deleted.

| ADR | Decision |
|---|---|
| [0001](0001-sdd-workflow-and-artifacts.md) | Spec-driven workflow with repo-file artifacts and shared agent skills |
| [0002](0002-course-material-is-reference-only.md) | Course material is reference only; our code is a rewritten, attributed derivative |
| [0003](0003-poll-based-selector.md) | The selector multiplexes with `poll()` |
| [0004](0004-bounded-resolver-pool.md) | Name resolution runs on a bounded worker pool |
| [0005](0005-connect-only.md) | Only `CONNECT` is supported |
| [0006](0006-text-management-protocol-over-tcp.md) | The management protocol is line-based text over TCP |
| [0007](0007-shared-user-store-with-roles.md) | One user store with roles, isolated and hardened |
| [0008](0008-auth-required-by-default.md) | Username/password authentication is required by default |
| [0009](0009-volatile-runtime-state.md) | Users, settings and metrics live in memory only |
| [0010](0010-access-log-ring-buffer.md) | Access records go through a ring buffer drained by the selector |
| [0011](0011-linux-reference-platform.md) | Linux x86_64 is the reference platform; macOS for development |
| [0012](0012-test-and-tooling-languages.md) | Unit tests in C with `check`; tools in Go and Python |
| [0013](0013-manual-delivery-with-make-dist.md) | Deliveries are produced manually with `make dist` |
| [0014](0014-report-markdown-to-committed-pdf.md) | The report is Markdown rendered to a committed PDF |
| [0015](0015-pr-only-conventional-commits.md) | Squash-merged PRs with Conventional Commits |
| [0016](0016-docker-compose-lab.md) | Build profiles and a Docker Compose lab |
| [0017](0017-layered-module-architecture.md) | Layered module architecture with downward-only dependencies |
| [0018](0018-sequential-address-attempts.md) | Resolved addresses are tried one at a time, in resolver order |
| [0019](0019-deny-loopback-destinations.md) | Loopback destinations are denied by default |
| [0020](0020-client-uses-selector.md) | The management client uses the same non-blocking selector |
| [0021](0021-session-state-machine.md) | Session state machine with per-phase deadlines and a lingering close |
| [0022](0022-dissector-read-tap.md) | Dissectors tap relay bytes on the read path, behind a fixed interface |
| [0023](0023-single-non-recursive-makefile.md) | One non-recursive Makefile with build profiles |
| [0024](0024-report-in-spanish.md) | The report is written in Spanish for readers outside the project |
