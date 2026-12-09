# Access and accounting: tasks

Vertical slices, each shippable and testable on its own. Each slice adds its sources and test binary to the Makefile lists set up by 0001/T1. Numbers in parentheses are acceptance criteria in `requirements.md`.

Cross-spec blockers on 0002 name the module because 0002's task numbers are not fixed yet; `/to-tickets` replaces them with `0002/Tn`.

- [ ] T1 `sha256` and `secret`: own SHA-256 with NIST vectors and split-feed tests; `/dev/urandom` seed read once, salt derivation, constant-time compare, wipe (1, 2, 5; NFR-011, C-003). Blocked by: 0001/T1.
- [ ] T2 `users` store core: name and password validation, roles, add, delete, set password, set role, the FR-033 invariants, constant-time authentication with the dummy entry, `users_next` listing (3, 4, 6–12; FR-030, FR-033, NFR-011, NFR-013). Blocked by: T1.
- [ ] T3 `users` session index: `struct access_session`, attach and detach, revoke on delete and on demotion, `keep_socks_sessions`, per-user byte and session counters (13–16; FR-032, FR-021, NFR-017). Blocked by: T2.
- [ ] T4 `settings`: the S5MP §6 table, case-insensitive lookup, strict parsing and canonical rendering, pull getters, the `log-level` push and the `no-auth` warning (17–21; FR-031, NFR-008, NFR-009, NFR-021, NFR-024, ADR-0008). Blocked by: 0001/T1, 0002/T5.
- [x] T5 `metrics`: event functions, the 28-name snapshot in S5MP §5 order, peak, floors, reply bounds, resolve average and max, uptime (22–26; FR-020, FR-021, FR-022). Blocked by: 0001/T1.
- [ ] T6 Access record formatter: `struct access_record`, `accesslog_format` with addresses, outcome field, `\xHH` escaping and truncation, tested against the ADR-0010 example; amend ADR-0010's record-format section with the refinements in design.md (27–31; FR-040, FR-041, FR-042, NFR-013). Blocked by: 0001/T1, 0002/T3.
- [ ] T7 Access log ring and drain: append with drop-oldest and `log_dropped`, attach and detach with flag restore, one-chunk-per-callback drain through the selector, error handling, last-N query by sequence number; socketpair partial-write test (32–36; FR-040, FR-043, NFR-007, NFR-017, C-005, ADR-0010). Blocked by: T5, T6, 0002/T6.
- [ ] T8 `access` aggregate, `seed` and `credlog.h`: `access_init`/`access_destroy`, `seed_apply` with `name:password` splitting, validation, duplicates, capacity, password wipe and the startup warnings, and the D2 credential sink header (37–41; FR-034, BR-010, BR-011, ADR-0007, ADR-0008). Blocked by: T3, T4, T7.
