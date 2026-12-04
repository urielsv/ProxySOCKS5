# All changes reach main through squash-merged PRs with Conventional Commits

Nobody pushes to `main`. Work happens on `<type>/<slug>` branches and reaches `main` through a reviewed PR that is squash-merged, so the PR title becomes the commit on `main` and must be a Conventional Commit (BR-020, BR-021). Types and scopes are listed in `AGENTS.md`. Enforcement is layered:

| Layer | Check |
|---|---|
| Local git hooks (`.githooks/`) | `commit-msg` validates the message format; `pre-commit` runs `clang-format` on staged C files |
| Agent hooks (`.kiro/hooks/`, `.claude/settings.json`) | Block pushes to `main`, force pushes, `reset --hard`, `clean -f`, `branch -D` and `--no-verify` |
| CI (`.github/workflows/`) | PR title format; build, tests, sanitizers, static analysis, format, conformance and stress smoke (NFR-018) |
| GitHub branch protection | Required reviews and checks on `main` (configured by the repository owner) |

Squash merging keeps `main` readable while the branch history stays in the PR. The statement asks for transparent history (§3); PR records show who wrote and reviewed what (BR-001).

## Considered options

- **Merge commits.** Keep every commit, but `main` fills with "fix typo" commits whose messages nobody checked.
- **Node-based commitlint locally.** Standard, but forces Node on every C developer; the local hook is a small shell regex and CI enforces the full format.

## Consequences

- Local hooks are opt-in per clone (`git config core.hooksPath .githooks`); CI is the real gate.
- Commits inside a PR should still be conventional, since they show up in the PR record.
