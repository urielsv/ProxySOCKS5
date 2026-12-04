# Deliveries are produced manually with `make dist`, not by a CD pipeline

Each delivery is built once, by hand, with `make dist`. The script in `tools/dist/` does a full-history `git clone` of the current commit, runs `make` and `make test` inside the clone, checks that the report PDF is committed and newer than its sources (ADR-0014), and writes `dist/<name>.tar.gz` plus its SHA-256. The team then publishes a GitHub Release with the tarball, the checksum, prebuilt Linux and macOS binaries and the report PDF: the product (BR-024).

The statement requires the tarball to be a clone of the repository with its history (BR-005), so there is nothing to assemble beyond the clone, and it happens twice per term. A release pipeline triggered by tags would be more machinery than the task.

## Considered options

- **Tag-triggered CD workflow.** Automates something done twice, needs its own secrets and permissions, and still requires a human to upload to Campus ITBA.
- **Manual `tar` of a working copy.** Risks shipping uncommitted files or a shallow history.

## Consequences

- CI runs the `make dist` checks on every PR (without publishing), so the delivery cannot silently break.
- `make dist` refuses to run with uncommitted changes.
