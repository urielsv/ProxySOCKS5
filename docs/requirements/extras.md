# Extras: what we add beyond the statement

Everything the team adds on top of the **statement**, so graders and teammates can tell required work from our own choices. Keep this file in sync with every `origin: team` row and every *(team)* detail.

## Added requirements (`origin: team`)

| ID | Summary | Why |
|---|---|---|
| FR-008 | `BIND` and `UDP ASSOCIATE` answered with `0x07` | Explicit scope boundary, ADR-0005 |
| FR-009 | Method negotiation policy (`0x02` default, `0x00` opt-in, `0xFF`) | Security, ADR-0008 |
| FR-010 | RFC 1929 failure handling and length limits | Edge cases of RFC 1929 |
| FR-011 | Malformed handshake handling | Robustness |
| FR-012 | Graceful shutdown on signals | Clean demos, valgrind runs |
| FR-013 | Loopback destinations denied by default | Protects the management port, ADR-0019 |
| FR-014–FR-016 | Early data kept, complete replies delivered before close, destination validation and IP literals in ATYP `0x03` | Real client behaviour, research #5 |
| FR-032, FR-033 | User deletion closes sessions; last-admin invariants | Security, ADR-0007 |
| FR-034 | Volatile user store and settings | Scope, ADR-0009 |
| FR-041–FR-043 | Access record fields, failed-auth records, query via management | Answers §1.8's complaint scenario, ADR-0010 |
| FR-052 | Versioned greeting, admin-only management | ADR-0006, ADR-0007 |
| FR-054 | Watch mode in the management client | Live verification, ADR-0016 |
| FR-055 | Management client on the non-blocking selector | Removes grading risk, ADR-0020 |
| FR-061, FR-062 | Dissector switch and admin-only credential query | D2 design room |
| NFR-002 | No descriptor ceiling below `RLIMIT_NOFILE` | ADR-0003 |
| NFR-005 | Reproducible stress tests | Report credibility |
| NFR-025 | Stress pass criteria and the no-proxy baseline | Report credibility, research #6 |
| NFR-006 | No head-of-line blocking between peers | Availability |
| NFR-008–NFR-010, NFR-012, NFR-024 | Timeouts, limits, backpressure on `EMFILE`, bounded resolver, buffer size | Availability, ADR-0004 |
| NFR-011, NFR-013–NFR-015 | Security baseline, input validation, brute-force limits, isolation | ADR-0007, ADR-0008 |
| NFR-016–NFR-018 | Sanitizer/valgrind cleanliness, exactly-once release, CI gate | Quality |
| NFR-021 | Leveled operational log | Operability |
| NFR-022 | Build profiles and the Docker Compose lab | ADR-0016 |
| NFR-023 | Linux reference, macOS for development | ADR-0011 |
| C-006, C-007 | English everywhere; course material untouched | ADR-0002 |
| BR-020–BR-024 | PR workflow, Conventional Commits, SDD, staff questions log, manual delivery | ADR-0001, ADR-0013, ADR-0015 |

## Team detail on statement requirements

| ID | Detail added |
|---|---|
| FR-001 | Target of 1000 sessions, not only 500 |
| FR-006 | Per-attempt timeout; sequential attempts; `0x05` preferred when any attempt was refused (ADR-0018) |
| FR-007 | errno → reply code mapping, including `0x02` for policy and `0x06` for connect timeout |

## Tooling and process (not graded features)

| Addition | Where | Decision |
|---|---|---|
| Agent skills (Matt Pocock) shared by Kiro, Claude Code and Codex | `.agents/skills/`, `skills-lock.json` | ADR-0001 |
| Diagram skill `diagram-design` (MIT, community) for architecture, state machine and sequence diagrams | `.agents/skills/diagram-design/`, output in `docs/diagrams/` | ADR-0001 |
| Project skill `nio-review` | `.agents/skills/nio-review/` | ADR-0001 |
| Git hooks: Conventional Commits check, clang-format | `.githooks/` | ADR-0015 |
| Agent guardrail hooks against pushes to `main` and destructive git | `tools/agents/git-guardrails.sh`, wired in `.kiro/hooks/` and `.claude/settings.json` | ADR-0015 |
| PR title check and tooling CI | `.github/workflows/` | ADR-0015 |
| Load generator, mock destinations, mock DNS (Go) | `tools/` | ADR-0012 |
| Protocol conformance tests (Python, pytest) | `tools/conformance/` | ADR-0012 |
| Profiling scripts (perf, valgrind, heaptrack) | `tools/profile/` | ADR-0016 |
| `make dist` delivery check | `tools/dist/` | ADR-0013 |
