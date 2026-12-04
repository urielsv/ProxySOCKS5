# Requirements catalog

The English, traceable form of the **statement** (`reference/course-material/20262-r0.txt`) plus the requirements the team added. Specs, tickets, tests and PRs cite these IDs.

| File | Prefix | Holds |
|---|---|---|
| [functional.md](functional.md) | `FR-` | What the **proxy**, the **management protocol** and the **management client** do. |
| [non-functional.md](non-functional.md) | `NFR-` | Qualities: performance, security, robustness, portability, operability. |
| [business-rules.md](business-rules.md) | `BR-` | Rules of the assignment and of the team's process: deliverables, grading conditions, workflow. |
| [constraints.md](constraints.md) | `C-` | Hard technical constraints that leave no design choice. |
| [extras.md](extras.md) | — | Index of every requirement with `origin: team`, i.e. what we add beyond the statement. |

## Conventions

- **Keywords** MUST, MUST NOT, SHOULD, SHOULD NOT and MAY follow RFC 2119, as the statement does.
- **Source** cites the statement section (`§1.4`, `§2.3`, `§3`) or the ADR that introduced the requirement.
- **Origin** is `statement` when the text comes from the statement, `team` when we added it. A `statement` requirement may gain team detail (defaults, edge cases); the detail is marked *(team)* inline.
- **Delivery** is `D1` (first delivery) or `D2` (second delivery only).
- **IDs are permanent.** A dropped requirement keeps its row with status `withdrawn` and a reason; its ID is never reused.
- **Open** marks a requirement waiting on information we do not have yet (for example the course staff's arguments document).

## Changing a requirement

Edit the row in a PR. If the change reverses a design decision, write or replace the ADR in the same PR. Keep `extras.md` in sync with every `origin: team` row.
