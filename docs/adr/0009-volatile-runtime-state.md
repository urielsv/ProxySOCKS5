# Users, settings and metrics live in memory only

The user store, settings and metrics are held in memory. The command line seeds them at startup; runtime changes made through the management protocol are lost on restart (FR-022, FR-034).

The statement explicitly allows volatile metrics (§1.6) and is silent about users and settings. Persisting them means a file format, atomic writes, file permissions for password hashes, and file writes that must not block the event loop. That is real work and real risk for no graded requirement.

## Considered options

- **Persist to a file on every change.** Survives restarts, but regular-file writes can block (they cannot be multiplexed), and a crash mid-write corrupts the store unless we write-and-rename.
- **Load from a config file at startup only.** Useful, but it is a new input format to validate and document while the arguments document (BR-010) is still pending.

## Consequences

- Both options are recorded in `docs/extensions.md`.
- Demos and stress runs start from a known state on every launch.
