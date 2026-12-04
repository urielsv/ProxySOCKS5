# Constraints

Hard limits that leave no design choice. Conventions in [README.md](README.md).

| ID | Constraint | Source | Origin |
|---|---|---|---|
| C-001 | All programs MUST be written in C11 (ISO/IEC 9899:2011), compiled with `-std=c11 -pedantic`, using POSIX.1-2008 interfaces (`_POSIX_C_SOURCE 200809L`). | §2.1 | statement |
| C-002 | The programs MUST build with the `make` command from a `Makefile` at the repository root. | §2.6 | statement |
| C-003 | Third-party libraries or code fragments MUST NOT solve the core of the assignment, MUST carry an OSI-approved license, and MUST be approved by the **course staff** through a forum thread that identifies the library (with version), its license and its purpose, before they are merged. | §2.8 | statement |
| C-004 | Code published by the **course staff** this term MAY be used and MUST be attributed. | §2.8 | statement |
| C-005 | Reads, writes and connection establishment MUST happen through subscriptions to the multiplexer and never block. Failing this fails the assignment. | §3 | statement |
| C-006 | Every artifact MUST be written in English, except the **course material** kept in `reference/course-material/`. | — | team |
| C-007 | The **course material** MUST NOT be built, linked or modified; our code is derived from it with attribution (ADR-0002). | — | team |
