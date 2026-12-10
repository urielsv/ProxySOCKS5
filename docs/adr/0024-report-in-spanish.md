# The report is written in Spanish for readers outside the project

The report (`docs/report/*.md` and the PDF built from them) is written in Spanish, the language of the course and of the statement. It is addressed to a reader who has not seen the repository: it explains each behaviour, limit and decision in its own words and points to repository paths for detail, instead of citing requirement IDs (`FR-xxx`, `NFR-xxx`) or ADR numbers. Code, comments, specs, ADRs, the requirements catalog and the S5MP/1 definition stay in English (constitution rule 5); the report is the one exception. The team decided this on 2026-12-10.

The graders read the report as a standalone document. IDs and ADR numbers are meaningful only inside the repository, and an English report adds a language barrier for a Spanish-speaking course.

## Considered options

- **English report that includes the English sources** (the S5MP/1 RFC, `docs/extensions.md`, the ADR index, README sections). One source per fact, but the result mixed repository jargon into the report and was not in the course's language.
- **Spanish report that includes English sources.** Keeps single sources, but produces a report in two languages.

## Consequences

- Sections 2, 5, 8, 9 and 11 summarise their English sources in Spanish instead of including them, so a change to the RFC, `docs/extensions.md` or the README "Building" and "Running" sections must also be reflected in the report by hand. The stress summary (`docs/report/stress/results.md`) and the captured command outputs are still included.
- The chart labels from `tools/stress/plot.py` are in Spanish.
- Diagrams in `docs/diagrams/export/` keep their English labels; their captions in the report are in Spanish.
