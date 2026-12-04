# The report is written in Markdown and rendered to a committed PDF

The report's sources are Markdown files in `docs/report/`, one per mandated section (BR-002), rendered to `docs/report/report.pdf` with pandoc. The PDF is committed in the PR that changes the sources. CI fails when the committed PDF is older than its sources. The report is written in English; the language is confirmed with the course staff (`docs/staff-questions.md`).

Because the delivery is a clone of the repository (BR-005), a PDF generated only at release time would never reach the graders. Markdown keeps the report reviewable in PRs, and the 11 sections can reuse the ADRs, the requirements catalog and the RFC instead of duplicating them.

## Considered options

- **`text/plain` UTF-8 report.** Allowed by the statement and needs no toolchain, but diagrams and tables are hard to read.
- **LaTeX.** Best typesetting, but harder for five people to edit and review.
- **PDF built only by CI.** Does not end up in the clone.

## Consequences

- The PDF is a binary file in git; it changes rarely, so history growth is small.
- Stress results (`docs/report/stress/`) and diagrams are embedded from files that tools regenerate.
