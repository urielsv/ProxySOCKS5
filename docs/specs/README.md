# Specs

One folder per spec: `docs/specs/NNNN-slug/`, numbered in creation order. `/to-spec` writes here; `/to-tickets` turns `tasks.md` into GitHub issues that link back. A spec is merged through its own PR before implementation starts, and updated in the PRs that change its behaviour.

## Index (first delivery)

| Spec | Covers |
|---|---|
| [0001 Build, CI and test harness](0001-build-ci-and-test-harness/requirements.md) | Makefile, profiles, CI, unit/conformance/e2e harness, definition of done |
| [0002 Event-loop core](0002-event-loop-core/requirements.md) | `common/` and `core/`: buffer, parser, netutil, log, cli, selector, stm, resolver pool |
| [0003 SOCKS5 session](0003-socks5-session/requirements.md) | Handshake parsers, state machine, connector, relay, dissector seam, server `main` |
| [0004 Access and accounting](0004-access-and-accounting/requirements.md) | User store, SHA-256, settings, metrics, access log |
| [0005 Management protocol and client](0005-management-protocol-and-client/requirements.md) | S5MP/1 server side and `socks5ctl` |
| [0006 Stress, lab and profiling](0006-stress-lab-and-profiling/requirements.md) | Go load generator, mocks, mock DNS, stress runs, Docker Compose lab, profiling scripts |
| [0007 Report and delivery](0007-report-and-delivery/requirements.md) | Report pipeline, diagrams, README, `make dist` |

## Definition of done

A ticket is done when all of these hold:

1. Every requirement ID it cites is covered by a test that fails without the change (red first), at the seam the spec's test plan names.
2. `make`, `make test`, `make asan` (tests under sanitizers) and `make format-check` pass locally; CI is green on Linux and macOS.
3. Changes to sockets, buffers, parsers, the selector or session states passed the `nio-review` skill, with no open findings.
4. `/code-review` found nothing blocking.
5. The spec, the RFC, `docs/requirements/extras.md` and `docs/extensions.md` are updated when behaviour or scope changed; an ADR is written or replaced when a decision changed.
6. No dead code, TODOs, commented-out code or compiler warnings.

## Files

### `requirements.md`

```md
# <Spec title>

Tracking issue: #<n>

## Problem
What is missing or broken, for whom. One paragraph.

## Requirements covered
- FR-xxx: <one line>
- NFR-xxx: <one line>

## Behaviour
Numbered acceptance criteria in RFC 2119 language, each testable:
1. WHEN <condition> THE <component> MUST <observable result>.

## Edge cases
Inputs and states that must be handled, each mapped to a criterion or a test.

## Out of scope
What this spec deliberately does not do, with a pointer to docs/extensions.md when deferred.
```

### `design.md`

```md
# <Spec title>: design

## Modules touched
Each module, its interface change, and why the seam sits there.

## Data and state
Structures, state-machine states and transitions, ownership and lifetimes.

## Failure handling
Every error path and the resource cleanup it triggers.

## Decisions
Links to ADRs; a new ADR if a decision meets the bar.

## Test plan
Unit tests at the seams, conformance tests, stress or lab scenarios.
```

### `tasks.md`

```md
# <Spec title>: tasks

Vertical slices, each shippable and testable on its own.

- [ ] T1 <slice> (FR-xxx). Blocked by: none.
- [ ] T2 <slice> (FR-xxx). Blocked by: T1.
```

Cross-spec blockers are written as `0002/T3`.
