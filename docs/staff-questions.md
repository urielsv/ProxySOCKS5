# Questions for the course staff

Drafts to post on the course forum (BR-023). Post in the language the forum uses; record the answer and date here, then update the affected requirement or ADR.

| # | Question | Why we ask | Status | Answer |
|---|---|---|---|---|
| 1 | May we use the `check` unit-test library (version as packaged by the distribution, LGPL-2.1-or-later), linked only into test binaries, never into the server or client? | C-003 approval; the course material's tests already use it (ADR-0012) | draft | — |
| 2 | Do development-only tools (a Go load generator, Python conformance tests, Docker Compose) need approval as libraries, given they are never part of the delivered programs? | C-003 scope | draft | — |
| 3 | When will the document defining the command-line options (§2.7) be published? | BR-010 is open | draft | — |
| 4 | May the report and all documentation be written in English? | ADR-0014; C-006 | draft | — |
| 5 | Patch `0002` of the selector/parser series was not in the material we received. Was it published? | Completeness of the course material (ADR-0002) | draft | — |
| 6 | May code derived from the course material be distributed under the MIT license, with attribution to its authors? | `LICENSE`, ADR-0002 | draft | — |
| 7 | On which operating system and architecture is the demo run? | ADR-0011 | draft | — |

## Forum post template (library approval, §2.8)

```
Subject: Library approval request — <library> <version>

Library: <name>, version <x.y.z>, <homepage URL>
License: <SPDX id>, OSI-approved: <link to opensource.org/licenses/...>
Purpose: <what we use it for and where it is linked>
Why it does not solve the core of the assignment: <one sentence>
```
