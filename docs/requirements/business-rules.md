# Business rules

Rules of the assignment and of the team's process. Conventions in [README.md](README.md).

## Assignment

| ID | Rule | Source | Origin |
|---|---|---|---|
| BR-001 | The assignment is group work graded as a group; a member who cannot show or defend their participation fails. Every member MUST author PRs and reviews in the repository history. | §3 | statement |
| BR-002 | The delivery MUST include a report in PDF or UTF-8 `text/plain` with these sections in this order: 1. Table of contents; 2. Detailed description of the protocols and applications; 3. Problems found during design and implementation; 4. Limitations; 5. Possible extensions; 6. Conclusions; 7. Test examples; 8. Detailed installation guide; 9. Configuration instructions; 10. Configuration and monitoring examples; 11. Design document (architecture). | §3a | statement |
| BR-003 | The delivery MUST include all source code and build files. | §3b | statement |
| BR-004 | A `README` at the root MUST describe: where every delivered material lives; how to build the executables; where the build artifacts end up; how to run each artifact and its options. | §3c | statement |
| BR-005 | The delivery MUST be a tarball produced by cloning the git repository, with its history; the repository therefore MUST contain every delivered material, including the report PDF. | §3 | statement |
| BR-006 | After delivering, the team MUST demonstrate the system with its own test cases and with cases the **course staff** provides that day. | §3 | statement |
| BR-007 | Passing requires ALL of: complete material; only approved libraries for their approved use; correct non-blocking I/O (C-005); correct partial reads and writes (NFR-007); a grade of at least 4/10. | §3 | statement |
| BR-008 | A delivery up to 24 h late (exclusive) is accepted but capped at 4/10. | §3 | statement |
| BR-009 | Where the statement is ambiguous the team MUST make and record a reasonable engineering decision (an ADR). | §2.9 | statement |
| BR-010 | **Open.** The command-line options both programs must handle are defined in a separate course-staff document not yet published. Until then the **course material** `args.c` option set is the baseline. | §2.7 | statement |
| BR-011 | The second **delivery** adds **dissectors** (FR-060–FR-062); the first excludes them, but the design MUST leave room for them. | §1.9 | statement |

## Team process

| ID | Rule | Source | Origin |
|---|---|---|---|
| BR-020 | Every change reaches `main` through a reviewed PR, squash-merged; nobody pushes to `main`. | ADR-0015 | team |
| BR-021 | Commit messages and PR titles MUST follow Conventional Commits with the types and scopes listed in `AGENTS.md`. | ADR-0015 | team |
| BR-022 | Work follows spec-driven development: requirement IDs → spec in `docs/specs/` → tickets on GitHub Issues → PR (ADR-0001). | ADR-0001 | team |
| BR-023 | Questions for the **course staff** are drafted in `docs/staff-questions.md`, posted on the course forum, and their answers recorded there. | §2.8 | team |
| BR-024 | Each **delivery** is produced manually with `make dist`, and published as a GitHub Release carrying the tarball, its SHA-256, prebuilt Linux and macOS binaries and the report PDF (ADR-0013). | §3 | team |
