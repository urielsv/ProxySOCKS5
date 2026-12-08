# Event-loop core guide

This guide explains how the event-loop core of ProxySOCKS5 works and why it is built that way. It covers `src/common/` and `src/core/`, the layers that spec [0002](../specs/0002-event-loop-core/requirements.md) defines and that every later spec builds on. Read it before you change the selector, a buffer, a parser, the resolver or the log, or before you write a session state machine on top of them.

The spec says *what* the core must do and the ADRs record *which* option was chosen. This guide connects the two to the code: what problem each piece solves, how it does it, what was rejected, and what breaks if you get it wrong.

![Module layers of the event-loop core](../diagrams/event-loop-layers.svg)

## Chapters

Read them in order the first time; each one uses the vocabulary of the ones before it.

| # | Chapter | You will learn |
|---|---|---|
| 1 | [Non-blocking I/O](01-non-blocking-io.md) | Why one blocking call fails the assignment, how partial transfers and `EAGAIN`/`EINTR`/`EINPROGRESS` are handled, and how backpressure works |
| 2 | [Buffer and parser](02-buffer-and-parser.md) | The zero-copy buffer, the byte-at-a-time parser engine, and the small `netutil` and `cli` helpers |
| 3 | [The selector](03-selector.md) | `poll` versus `select` and epoll/kqueue, the slot table, generation ids, dispatch rules, close exactly once |
| 4 | [Wake-ups and deadlines](04-wakeups-and-deadlines.md) | The self-pipe trick, async-signal safety, monotonic deadlines, why timeouts fire after I/O |
| 5 | [The state machine](05-state-machine.md) | The `stm` engine, per-state deadlines (ADR-0021), and the owner-release rule |
| 6 | [The resolver pool](06-resolver.md) | Why `getaddrinfo` needs threads, the bounded pool, the job lifecycle and cancellation |
| 7 | [Logging](07-logging.md) | Direct mode and ring mode, and why the loop never writes stderr directly |
| 8 | [Life of a request](08-life-of-a-request.md) | One SOCKS5 CONNECT walked through every piece, with what spec 0003 adds |

## Status of the code

At the time of writing the core lives on feature branches that are not merged into `main` yet: `feat/core-buffer`, `feat/parser-engine`, `feat/netutil`, `feat/cli-validators`, `feat/core-log`, `feat/selector-poll`, `feat/selector-wake`, `feat/selector-deadlines`, `feat/session-stm`, `feat/resolver-pool` and `feat/selector-log-sink`. Read a file before merge with `git show origin/feat/<branch>:<path>`. File paths in this guide are the paths those files will have on `main`.

Where review fixes are still landing, the guide describes the intended behaviour and says so.

## Running the tests

Every chapter ends with a "Try it" section that names unit tests. They use [check](https://libcheck.github.io/check/) and build into one binary per test file:

```sh
make test                                  # build and run every unit-test binary
make PROFILE=debug test                    # same, -O0 -g3, asserts enabled
make asan                                  # ASan + UBSan (NFR-016)
make tsan                                  # ThreadSanitizer, for the resolver (ADR-0004)
build/debug/tests/core/selector_test       # one binary
CK_VERBOSITY=verbose CK_RUN_CASE=dispatch build/debug/tests/core/selector_test
```

`release` and `profile` builds define `NDEBUG`, so an `assert` vanishes there. The core never relies on an `assert` for anything a peer or a command line can reach (spec 0002, "Failure handling").

## Conventions

- Requirement IDs (`C-`, `NFR-`, `FR-`) point into [`docs/requirements/`](../requirements/README.md); ADR numbers point into [`docs/adr/`](../adr/README.md); "criterion *n*" is a numbered acceptance criterion in the [0002 requirements](../specs/0002-event-loop-core/requirements.md).
- Terms in **bold** in the glossary ([`GLOSSARY.md`](../../GLOSSARY.md)) keep their glossary meaning: **session**, **destination**, **access record**, **course material**.
- "The course code" means the patches in `reference/course-material/parches/`. They are used only for comparison; our files are rewritten, attributed derivatives (C-004, ADR-0002).
- Diagram sources (HTML) and exports (SVG, PNG) live in [`docs/diagrams/`](../diagrams/).
