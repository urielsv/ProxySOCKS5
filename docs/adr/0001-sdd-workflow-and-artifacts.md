# Spec-driven workflow with repo-file artifacts and shared agent skills

The team uses spec-driven development driven by Matt Pocock's skills (`.agents/skills/`, pinned in `skills-lock.json`), with every artifact stored as a file in the repository: requirements in `docs/requirements/`, specs in `docs/specs/`, decisions in `docs/adr/`, protocol definitions in `docs/rfc/`. GitHub Issues hold only tickets, which link to those files. `AGENTS.md` is the single source of agent rules; `CLAUDE.md` imports it and a Kiro steering file includes it.

We chose this because the five members use different agents (Kiro, Claude Code, Codex and others), and because the delivery is a clone of the repository (BR-005): anything that lives only in GitHub Issues or in one agent's private folder never reaches the graders.

## Considered options

- **GitHub Spec Kit (`specify`).** Supports several agents, but generates per-agent command files, overwrites its constitution on re-init and recommends switching agents rather than running them side by side. It would also be a second SDD process competing with the skills. Its one good idea, a constitution, became the "Constitution" section of `AGENTS.md`.
- **Kiro-native specs in `.kiro/specs/`.** Invisible to Claude and Codex users.
- **Specs as GitHub issues.** Not part of the tarball.

## Consequences

- Skills are committed: `.agents/skills/` holds the files, `.kiro/skills/` and `.claude/skills/` hold relative symlinks. Contributors on Windows work inside WSL so the symlinks resolve.
- Updating skills is a PR that runs `npx skills@latest update` and commits the new lock file.
- Project-specific skills (for example `nio-review`) live next to the community ones in `.agents/skills/`.
