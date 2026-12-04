# Specs

One folder per spec: `docs/specs/NNNN-slug/`, numbered in creation order. `/to-spec` writes here; `/to-tickets` turns `tasks.md` into GitHub issues that link back. A spec is merged through its own PR before implementation starts, and updated in the PRs that change its behaviour.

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
