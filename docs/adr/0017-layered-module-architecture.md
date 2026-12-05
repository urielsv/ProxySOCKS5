# Layered module architecture with downward-only dependencies

The code is split into layers. Each layer depends only on the layers below it, and nothing calls upward except through function-pointer interfaces that the higher layer registers (`fd_handler`, state-machine handlers, resolver completion callbacks).

```text
src/
├── common/        buffer, parser, netutil (address formatting), cli (POSIX getopt helpers), log
├── core/          selector (poll, self-pipe, per-fd deadlines), stm, resolver (bounded pool)
├── server/
│   ├── main.c     wiring: arguments, listeners, signals, event loop
│   ├── socks5/    hello, auth, request (byte-stream parsers), connector, relay, session
│   ├── access/    users (store + roles), sha256, settings, metrics, accesslog, credlog (D2)
│   ├── mgmt/      parser, commands (pure request → reply functions), session
│   └── dissect/   dissector interface and registry (no dissectors in D1)
└── client/        main.c, mgmt client (on the same selector, ADR-0020)
tests/             check unit tests, mirroring src/
```

`main → {socks5, mgmt} → {access, dissect} → core → common`. `common/` and `core/` are shared by both programs. `socks5/` and `mgmt/` never include each other; both read and change shared state only through `access/`.

A strict layering keeps each module testable by itself: parsers and management commands are pure functions over bytes and state, so most behaviour is covered by unit tests without sockets.

## Considered options

- **Flat `src/` like the course material.** Fine for six files, but by the end the project will have about 30 modules, and a flat layout hides which ones may call which.
- **One library per layer with its own Makefile.** Enforces boundaries at link time, but a recursive build adds complexity that a single non-recursive Makefile avoids.

## Consequences

- Timeouts are per-registration deadlines that the selector checks on every loop iteration, with the `poll` timeout set to the nearest deadline. No separate timer module.
- Settings are read where they are used (pull). A change takes effect on the next read, so no observer machinery is needed. Buffer size applies to sessions created after the change.
- Management commands are pure functions `(command, state) → reply`, so `mgmt/session` is the only management code that does I/O.
