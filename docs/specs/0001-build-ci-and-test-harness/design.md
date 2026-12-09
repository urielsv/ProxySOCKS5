# Build, CI and test harness: design

## Modules touched

### `Makefile` (new, root)

One non-recursive Makefile (ADR-0023). Profile targets re-invoke the same Makefile with a different `PROFILE`; there is still one dependency graph per invocation.

```make
PROFILE  ?= release
PROFILES := release debug asan tsan profile
ifeq ($(filter $(PROFILE),$(PROFILES)),)
$(error PROFILE must be one of: $(PROFILES))
endif

B        := build/$(PROFILE)
UNAME_S  := $(shell uname -s)

CFLAGS_release := -O2 -DNDEBUG
CFLAGS_debug   := -O0 -g3
CFLAGS_asan    := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CFLAGS_tsan    := -O1 -g -fsanitize=thread
CFLAGS_profile := -O2 -g -fno-omit-frame-pointer -DNDEBUG
LDFLAGS_asan   := -fsanitize=address,undefined
LDFLAGS_tsan   := -fsanitize=thread

ALL_CPPFLAGS := -D_POSIX_C_SOURCE=200809L -Isrc $(CPPFLAGS)
ALL_CFLAGS   := -std=c11 -pedantic -Wall -Wextra -Werror $(CFLAGS_$(PROFILE)) $(CFLAGS)
ALL_LDFLAGS  := $(LDFLAGS_$(PROFILE)) $(LDFLAGS)
DEPFLAGS     := -MMD -MP
```

User `CFLAGS`, `CPPFLAGS` and `LDFLAGS` append to the project flags instead of replacing them, so `-Werror` and the standard cannot be dropped by accident.

Release and profile define `NDEBUG`, so profiling measures the shipped binary: asserts guard only preconditions no input can reach (0002 design, error handling), the release-profile buffer test proves the `size_t` bounds checks hold without asserts (0002 criterion 6), and `parser_definition_valid` stays a debug-only assertion (ADR-0016).

**Sources.** Each program's sources are its directories (ADR-0017), found with `wildcard`, so adding a module means adding the file and no Makefile edit, and parallel tickets do not conflict on a list:

```make
CORE_SRCS   := $(wildcard src/common/*.c src/core/*.c)
SERVER_SRCS := $(wildcard src/server/*/*.c)          # every server module except main.c
CLIENT_SRCS := $(filter-out src/client/main.c,$(wildcard src/client/*.c))
TEST_SRCS   := $(shell find tests -name '*_test.c')
```

Only `src/` and `tests/` are ever searched, so `reference/` is never built (C-007).

**Archives.** `$(B)/libcore.a` holds `common/` and `core/`; `$(B)/libserver.a` and `$(B)/libclient.a` hold everything of each program except `main.c`. Programs link `main.o` plus their archive plus `libcore.a`; test binaries link all three archives, and the linker pulls only the members a test needs. An archive with no sources is left out of the link line (`$(if $(CORE_SRCS),$(B)/libcore.a)`), because macOS `ar` refuses to create an empty archive and T1 has none.

**Binaries.** The link writes `$(B)/bin/socks5d` and `$(B)/bin/socks5ctl`. `bin/<name>` is refreshed from it on every `make` by a rule that always runs and copies only when the contents differ:

```make
bin/%: $(B)/bin/% FORCE | bin
	@cmp -s $< $@ || cp $< $@
```

This is what keeps `bin/` equal to the last profile built (criterion 6); a plain timestamp rule would keep an `asan` binary after a later up-to-date `release` build.

**Directories** are order-only prerequisites (`| $(@D)`), so `-j` builds never race on `mkdir` (criterion 12). Dependency files `$(B)/**/*.d` are `-include`d.

**`check`.** Evaluated lazily, only by test rules:

```make
CHECK_CFLAGS = $(patsubst -I%,-isystem %,$(shell pkg-config --cflags check))
CHECK_LIBS   = $(shell pkg-config --libs check)
```

`-isystem` keeps `check.h`'s variadic macros from tripping `-pedantic -Werror`. Test objects depend on an order-only `check-dep` target that runs `pkg-config --exists check` and otherwise fails with "check not found: apt install check libsubunit-dev pkg-config, or brew install check pkg-config".

**Platform flags.** `-D_DARWIN_C_SOURCE` is needed on macOS only by the one platform file that uses `SO_NOSIGPIPE` (ADR-0011). The 0002 ticket that adds that file adds one target-specific line, `$(B)/src/common/<file>.o: ALL_CPPFLAGS += -D_DARWIN_C_SOURCE` under `ifeq ($(UNAME_S),Darwin)`. No other file gets it.

**Sanitizer runtime options**, exported to `test`, `conformance` and `stress-smoke` recipes:

| Profile | Environment |
|---|---|
| `asan` | `ASAN_OPTIONS=detect_leaks=$(LSAN):strict_string_checks=1:check_initialization_order=1` and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`; `LSAN` is 1 on Linux, 0 on Darwin (LeakSanitizer is unsupported there and aborts if forced) |
| `tsan` | `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1` |

**Targets.**

| Target | Recipe |
|---|---|
| `all` (default) | `sh tools/agents/ensure-git-hooks.sh`, then `bin/socks5d bin/socks5ctl` |
| `release`, `debug`, `profile` | `$(MAKE) PROFILE=<p> all` |
| `asan`, `tsan` | `$(MAKE) PROFILE=<p> all test` |
| `test` | build `$(TEST_BINS)`, then `sh tools/test/run-unit.sh $(TEST_BINS)` with `WRAPPER` and the sanitizer environment |
| `lint` | `cppcheck` then `clang-tidy` over `$(CORE_SRCS) $(SERVER_SRCS) $(CLIENT_SRCS)` and both `main.c` |
| `format`, `format-check` | `$(CLANG_FORMAT) -i`, or `--dry-run --Werror`, over `find src tests -name '*.[ch]'` |
| `conformance` | `all`, then `$(PYTHON) -m pytest tools/conformance` with `SOCKS5D`, `SOCKS5CTL`, `SOCKS5D_WRAPPER` and the sanitizer environment |
| `stress-smoke` | `all`, then `sh tools/stress/smoke.sh` with `SOCKS5D`, `SOCKS5CTL` and the sanitizer environment |
| `clean` | `rm -rf build bin` |

`lab`, `lab-down`, `lab-tmux` are added by 0006 and `dist` by 0007, in the same style. `CLANG_FORMAT ?= clang-format`, `CPPCHECK ?= cppcheck`, `CLANG_TIDY ?= clang-tidy`, `PYTHON ?= python3`.

`lint` flags: `cppcheck --std=c11 --enable=warning,performance,portability --error-exitcode=1 --inline-suppr --suppress=missingIncludeSystem -D_POSIX_C_SOURCE=200809L -Isrc`, and `clang-tidy --quiet <files> -- $(ALL_CPPFLAGS) -std=c11`. Checks live in `.clang-tidy`: `-*,bugprone-*,cert-*,clang-analyzer-*,performance-*,portability-*,misc-*`, with `WarningsAsErrors: '*'`; each disabled check carries a one-line reason in the file (`bugprone-easily-swappable-parameters` and `misc-include-cleaner` to start).

### `tests/` (new)

`tests/` mirrors `src/` (ADR-0017): the test for `src/core/selector.c` is `tests/core/selector_test.c` and builds to `build/<profile>/tests/core/selector_test`. Tests include public headers by their path under `src/` (`#include "core/selector.h"`) and test through the public interface; they never `#include` a `.c` file. A test binary runs alone with `CK_RUN_SUITE` and `CK_RUN_CASE` to narrow it during `/tdd`.

Shared support, compiled into every test binary:

```c
/* tests/support/test_main.h */
#include <check.h>

/* Defined once by each *_test.c: the suite that file contributes. */
Suite *test_suite(void);

/* Runs suite; EXIT_SUCCESS only if at least one test ran and none failed or errored.
 * mode is CK_ENV for normal runs (CK_VERBOSITY decides), CK_SILENT for nested runs. */
int test_run(Suite *suite, enum print_output mode);
```

`tests/support/test_main.c` defines `test_run()` and `int main(void) { return test_run(test_suite(), CK_ENV); }`. `check`'s fork mode stays on by default, so a crash or a sanitizer abort fails one test instead of the binary.

`tests/support/harness_test.c` is the sample test of T1 and tests the harness itself: `test_run()` returns `EXIT_SUCCESS` for a suite with one passing case, `EXIT_FAILURE` for one failing case, and `EXIT_FAILURE` for a suite with no cases (criterion 15). The inner suites run with `CK_NOFORK` and `CK_SILENT`.

Further shared helpers (for example a `socketpair` with a tiny `SO_SNDBUF` for partial-write tests) go into `tests/support/` on their second real use, not before.

### `tools/test/run-unit.sh` (new)

POSIX `sh`. Arguments: test binaries. For each: run it (under `$WRAPPER` if set), record its exit status, continue. When `WRAPPER` is set it exports `CK_FORK=no` and `CK_TIMEOUT_MULTIPLIER=10`. Prints `unit: <n> binaries, <f> failed: <names>` and exits 1 when `f > 0` or `n = 0`.

### `tools/conformance/` (new, Python 3.10+ and pytest)

```text
tools/conformance/
├── README.md            how to run, how to add a case, coverage matrix pointer
├── requirements.txt     pytest pinned to one version
├── conftest.py          fixtures: proxy, proxy_with, fresh_proxy, mocks, seed
├── harness/
│   ├── socks5.py        message builders and reply parser
│   ├── chunking.py      chunked sender, exact reader, close detection
│   ├── mocks.py         in-process mock destinations
│   ├── proxy.py         ProxyProcess: start, readiness, stop, stderr scan
│   └── mgmt.py          minimal S5MP/1 client for settings
├── test_harness.py      self-tests of harness/ (no proxy)
├── test_connect.py      first proxy case (T4)
└── e2e/
    └── test_clients.py  curl and socks5ctl (T5)
```

Interfaces at the seam the other specs' tests use:

```python
# harness/socks5.py
def greeting(methods: bytes) -> bytes
def auth(user: bytes, password: bytes, ver: int = 1) -> bytes
def request(cmd: int, atyp: int, addr: bytes, port: int, rsv: int = 0) -> bytes
def connect_ipv4(host: str, port: int) -> bytes      # ATYP 0x01
def connect_ipv6(host: str, port: int) -> bytes      # ATYP 0x04
def connect_name(name: bytes, port: int) -> bytes    # ATYP 0x03, raw bytes so invalid names are expressible
@dataclass(frozen=True)
class Reply: ver: int; rep: int; rsv: int; atyp: int; addr: bytes; port: int
def read_reply(sock, timeout: float) -> Reply        # reads exactly one complete reply

# harness/chunking.py
class Mode(Enum): WHOLE, BYTE, RANDOM, PIPELINED
def send_chunked(sock, data: bytes, mode: Mode, rng: random.Random) -> None
def recv_exact(sock, n: int, timeout: float) -> bytes
class Close(Enum): FIN, RST, OPEN                    # OPEN: no close observed
def wait_close(sock, timeout: float, drain: bool = True) -> Close

# harness/mocks.py  (each runs on a daemon thread, binds 127.0.0.1 or ::1 on port 0)
class Echo, Sink, Source, Silent, Reset:             # Sink.received() -> bytes; Source(pattern) writes forever
    address: tuple[str, int]; close() -> None
def refused_port(family) -> tuple[str, int]          # bound then closed, never listening

# harness/proxy.py
class ProxyProcess:
    socks: tuple[str, int]; mgmt: tuple[str, int]
    admin: tuple[str, str]; user: tuple[str, str]
    def start(self, timeout: float) -> None          # raises with captured stderr on failure
    def stop(self) -> None                           # SIGTERM; asserts exit 0 and a clean stderr

# harness/mgmt.py
def apply_settings(addr, admin, settings: dict[str, str]) -> None   # LOGIN, one SET each, QUIT; raises on -ERR
```

`wait_close` usually drains pending bytes to observe FIN or RST. With `drain=False`, a peekable byte returns `OPEN` and stays buffered, since a portable socket read cannot observe FIN past pending data without consuming it.

`PIPELINED` sends every message passed in one `send`; `BYTE` sets `TCP_NODELAY` and pauses 2 ms between bytes. The kernel may still coalesce, so this mode is best effort; parsers are proven byte-by-byte in 0003's unit tests.

Fixtures:

| Fixture | Scope | Gives |
|---|---|---|
| `proxy_with(settings)` | session, cached per frozen settings | a running proxy with those settings applied; tests must not change its settings |
| `proxy` | session | `proxy_with({"allow-loopback": "on"})` |
| `fresh_proxy` | function | its own proxy, for tests that change settings or users, or kill sessions |
| `echo`, `sink`, `source`, `silent`, `reset` | function | mocks on 127.0.0.1; `_v6` variants on `::1` |
| `rng` | function | `random.Random(seed)`; the seed comes from `CONFORMANCE_SEED` or is drawn once per run and printed by `pytest_report_header` |

`ProxyProcess` launches `$SOCKS5D_WRAPPER $SOCKS5D` with the listen and management addresses on 127.0.0.1, a SOCKS **user** and the first admin from the command line (options per 0003's CLI module, BR-010), and free ports picked by binding port 0 and closing. Readiness is a connect loop on both ports with a 5 s budget, scaled by `CONFORMANCE_TIME_SCALE` (10 under valgrind). It starts the process in its own process group so finalizers can kill everything on interrupt.

### `tools/stress/smoke.sh` (new)

POSIX `sh`. Builds 0006's load generator and echo mock with `go build` into `build/tools/`, raises `ulimit -n` to 4096 (fails with the current limit in the message if it cannot), starts the echo mock and `$SOCKS5D` on loopback, runs `socks5ctl SET allow-loopback on`, then runs the load generator with: 500 sessions, opened at 100/s, held 30 s, heartbeat 64 B every 1 s, ATYP `0x01`, RFC 1929 authentication, thresholds `handshake_p99_ms=1000`, `echo_p99_ms=100`. It writes the NFR-005 files to `build/stress-smoke/<run-id>/` (run id format of research #6, test name `smoke`), stops the proxy with `SIGTERM`, and exits non-zero on a failed criterion, a non-zero proxy exit, or a sanitizer report in `proxy.log`. There is no reference run: the smoke is a gate, its numbers are never reported, so the NFR-025 reference-run rule does not apply.

### `.github/workflows/ci.yml` (new) and `stress.yml` (new)

`ci.yml` triggers on `pull_request` and `push` to `main`, `permissions: contents: read`, concurrency group per ref with `cancel-in-progress` for PRs. Jobs, with stable names:

| Job | Runner | Steps |
|---|---|---|
| `build-test (ubuntu-latest)`, `build-test (macos-latest)` | matrix, `fail-fast: false` | install `check` (+ `libsubunit-dev` on Linux) and `pkg-config`; `make -j`; `make test -j`; `make asan -j` |
| `static` | ubuntu | install pinned `clang-format`, `clang-tidy`, `cppcheck`; `make format-check`; `make lint` |
| `valgrind` | ubuntu | `make test PROFILE=debug WRAPPER="valgrind --error-exitcode=99 --leak-check=full --errors-for-leak-kinds=definite,indirect"`; from T4 also `make conformance` with the same `WRAPPER` |
| `tsan` | ubuntu | `make tsan` |
| `conformance` | ubuntu | `actions/setup-python`, `pip install -r tools/conformance/requirements.txt`; `make conformance PROFILE=asan` |
| `stress-smoke` | ubuntu | `actions/setup-go`; `make stress-smoke PROFILE=asan`; upload `build/stress-smoke/` as an artifact, also on failure |
| `dist` | ubuntu | checkout with `fetch-depth: 0`; `make dist` |

Linux jobs that run sanitizers first run `sudo sysctl vm.mmap_rnd_bits=28`; Ubuntu 24.04 runners default to 32 bits of mmap randomisation, which makes ASan and TSan abort at startup. `make -j` uses `$(getconf _NPROCESSORS_ONLN)`, which works on both systems. No job reads secrets (criterion 33).

`stress.yml` triggers on `schedule` (daily, 03:00 UTC) and `workflow_dispatch` with an input `test` (`A1`, `A2`, `B`, `all`). On ubuntu it applies the Linux tuning of research #6 §6, builds `make release`, runs 0006's stress runner, and uploads each `docs/report/stress/<run-id>/` with 30-day retention. Results are committed only by a human who curates them (NFR-005). GitHub-hosted runners are shared VMs, so `env.json` records `virtualization`, and numbers from them are labelled as such in the report.

`tooling.yml` stays; T1 only rewrites its header comment, which says the C gate does not exist yet.

## Data and state

The build has no runtime state. Its state on disk:

| Path | Owner | Lifetime |
|---|---|---|
| `build/<profile>/{src,tests}/**/*.{o,d}`, `lib*.a`, `bin/*`, test binaries | `make` | until `make clean` |
| `bin/socks5d`, `bin/socks5ctl` | `make` | copy of the last profile built |
| `build/tools/` | `smoke.sh` | Go binaries for the smoke |
| `build/stress-smoke/<run-id>/` | `smoke.sh` | one directory per smoke run |

Harness state: a `ProxyProcess` owns its child process group, its captured stderr file and its ports; mocks own their listening socket and accepted sockets; all are released in fixture finalizers in reverse creation order.

## Failure handling

| Failure | Handling |
|---|---|
| Unknown `PROFILE` | `$(error)` at parse time; nothing compiled |
| `check` or `pkg-config` missing | `check-dep` fails `make test` with install instructions; `make all` unaffected |
| Compiler warning | `-Werror` fails the object; no partial binary is copied to `bin/` because `bin/%` depends on the link |
| Test binary fails, crashes, times out | `run-unit.sh` records it, runs the rest, exits 1 |
| Wrapper reports errors | valgrind's `--error-exitcode=99` makes the binary's status non-zero |
| Proxy does not become ready | `ProxyProcess.start` kills the group and raises with the last 50 lines of stderr; one retry with new ports when stderr shows `EADDRINUSE` |
| Proxy dies during a test | the next socket operation fails; teardown reports the exit status and stderr |
| Proxy exits non-zero or prints a sanitizer report on `SIGTERM` | teardown fails the test that owned the fixture; for session-scoped fixtures, pytest reports it as an error on the last test using it |
| Proxy ignores `SIGTERM` for 10 s | `SIGKILL` to the group, then fail (FR-012) |
| Interrupted run | finalizers kill each process group; `smoke.sh` traps `INT TERM EXIT` and kills its children |
| Missing tool in the harness | explicit failure naming the tool (criterion 27) |
| Smoke cannot raise `RLIMIT_NOFILE` | exits 1 with the current soft and hard limits |

## Decisions

- ADR-0023 (one Makefile, targets), ADR-0016 (profiles), ADR-0012 (check, Python for conformance, Go for load), ADR-0011 (Linux reference, macOS dev), ADR-0013 (`make dist` checks in CI), ADR-0015 (hooks from `make`), ADR-0017 (layout, one shared archive).
- **`make asan` and `make tsan` also run the unit tests.** ADR-0023's table says "Build with that profile"; the definition of done already reads `make asan` as "tests under sanitizers", and a sanitizer build that runs nothing is of no use. T1 updates the two ADR-0023 rows in the same PR. Not a new decision, so no new ADR.
- **Unit tests live in `tests/`, mirroring `src/`** (ADR-0017). `AGENTS.md` ("next to the module") and ADR-0012 ("live next to each module") predate that layout; T1 corrects both lines.
- **Sources found by directory, not listed by name.** ADR-0023 says sources are listed per program; per-program directory sets keep that split while removing a merge-conflict hot spot. T1 records this in ADR-0023's text.
- **Conformance mocks are in-process Python, not the Go mocks.** Conformance assertions need to see what the **destination** received and when (early data FR-014, backpressure NFR-007), which is simplest in the same process as the test. The Go mocks exist for load (ADR-0012) and are used by the smoke. This stays within ADR-0012.
- **End-to-end tests are a pytest module under `tools/conformance/e2e/`** rather than a shell script, so they reuse the proxy fixture, port selection and teardown checks.
- **Settings for tests go through the management protocol**, not new command-line options, because the option set waits on BR-010 and `SET` is the contract (s5mp-v1 §6).

## Test plan

**Build self-checks (T1, run in `build-test`):** a CI step after `make asan` runs `make` and checks that `bin/socks5d` matches `build/release/bin/socks5d` (`cmp`); `make PROFILE=foo` must fail; `nm`/`otool -L` and `ldd` show no `check` symbols or library in `bin/`.

**Unit:** `tests/support/harness_test.c` (criteria 14–16). Every later module adds its `*_test.c`; T1's runner picks them up without Makefile edits.

**Harness self-tests (`tools/conformance/test_harness.py`, T3):** every mode of `send_chunked` reassembles to the input through `Echo` for 200 random inputs and seeds; `RANDOM` with the same seed gives the same split points; `wait_close` returns `FIN` against a peer that closes normally and `RST` against `Reset`; `Sink` returns exactly the bytes sent; `Silent` stops accepting data once its receive buffer fills; `refused_port` gives `ECONNREFUSED`; `socks5.read_reply` parses replies of ATYP `01`, `03` and `04` and rejects a short one. From T4, `ProxyProcess` is tested against small fake executables written by the test: one that exits 1 at start, one that never listens, one that prints `ERROR: AddressSanitizer` and exits 0 on `SIGTERM`, one that ignores `SIGTERM`; each must produce the failure in the table above.

**First proxy case (T4, `test_connect.py`):** `CONNECT` to `Echo` on 127.0.0.1 (ATYP `01`) and `::1` (ATYP `04`), with RFC 1929 authentication, each of the four chunking modes, then 64 KiB echoed and compared; reply is `00` with a complete address (FR-003, FR-004, FR-015).

**End-to-end (T5, `e2e/test_clients.py`):** a 1 MiB random file served by `http.server` on 127.0.0.1, fetched with `curl --socks5-hostname` to `localhost` (resolver, FR-005, FR-006 fallback when `::1` is tried first) and with `curl --socks5` (ATYP `01`); SHA-256 compared. Wrong password: curl fails and `socks5ctl LOG` shows the failed **authentication** record (FR-042). `socks5ctl`: `METRICS` shows `sessions_total ≥ 2` and `bytes_destination_to_client ≥ 2 MiB`; `USER ADD`, `USERS`, `USER DEL`; `SET connect-timeout 3` then `GET connect-timeout`; an unknown command exits 1 with the error on stderr.

**Stress smoke (T6):** the run itself; plus a run against a proxy stub that closes every connection must exit non-zero (checked once by hand in the T6 PR, recorded in its description).

**Conformance coverage matrix.** Every row of the edge-case table in research #5 and every reply code has an owner. The owning ticket writes the case with this harness, red first (definition of done item 1):

| Behaviour | Requirement | Module | Owner |
|---|---|---|---|
| `NMETHODS = 0` → `05 FF`, close | FR-009 | `test_negotiation.py` | 0003 |
| `02` chosen when offered; `00` only with `no-auth on`; none acceptable → `05 FF` | FR-009 | `test_negotiation.py` | 0003 |
| All handshake messages pipelined in one write | FR-011, NFR-003 | `test_negotiation.py` | 0003 |
| Malformed negotiation → `05 FF` | FR-011 | `test_negotiation.py` | 0003 |
| RFC 1929 `VER ≠ 01` → close without answer | FR-010, FR-011 | `test_auth.py` | 0003 |
| `ULEN = 0` or `PLEN = 0` → `01 01`, close | FR-010 | `test_auth.py` | 0003 |
| Bad credentials → real status at once, `VER 01` | FR-002, FR-010 | `test_auth.py` | 0003 |
| Failed authentication writes an access record | FR-042 | `test_auth.py` | 0004 |
| Domain length 0, lone `.` → `01` | FR-016 | `test_request.py` | 0003 |
| Bytes ≤ `0x20`, `0x7F`, ≥ `0x80` in a name → `01` | FR-016, NFR-013 | `test_request.py` | 0003 |
| Trailing dot passed to the resolver unchanged | FR-016 | `test_request.py` | 0003 |
| IP literal inside ATYP `03` connected directly | FR-016 | `test_request.py` | 0003 |
| Port 0, `0.0.0.0`, `::` → `01` | FR-016 | `test_request.py` | 0003 |
| `RSV ≠ 00` → `01` | FR-011 | `test_request.py` | 0003 |
| `BIND`, `UDP ASSOCIATE` → `07` | FR-008 | `test_replies.py` | 0003 |
| Unknown ATYP → `08` | FR-007 | `test_replies.py` | 0003 |
| Loopback and own listening addresses → `02` with `allow-loopback off` | FR-013 | `test_replies.py` | 0003 |
| Refused port → `05` | FR-007 | `test_replies.py` | 0003 |
| Unresolvable name (`.invalid`) → `04` | FR-007 | `test_replies.py` | 0003 |
| Connect deadline (`192.0.2.1`, `connect-timeout 1`) → `06` | FR-007, NFR-008 | `test_replies.py` | 0003 |
| `03` (`ENETUNREACH`) | FR-007 | unit test of the errno mapping; not reliably provoked on CI runners | 0003 |
| Resolver queue full → `01` | NFR-012 | unit test with TSan | 0002 |
| Success reply carries the destination-side local address, ATYP `01`/`04` | FR-015 | `test_replies.py` | 0003 |
| Failure reply is 10 bytes, `01 0.0.0.0:0` | FR-015 | `test_replies.py` | 0003 |
| Reply delivered before close, FIN not RST, even with unread client bytes; ≤ 10 s | FR-015 | `test_close.py` | 0003 |
| Bytes after the request forwarded on success, dropped on failure | FR-014 | `test_early_data.py` | 0003 |
| Handshake timeout closes an idle client | NFR-008 | `test_timeouts.py` | 0003 |
| Silent destination: proxy stops reading the client, others unaffected | NFR-006, NFR-007 | `test_relay.py` | 0003 |
| Max-clients: extra connection accepted and closed | NFR-009 | `test_limits.py` | 0003 |
| `SIGTERM` closes everything, exit 0 | FR-012 | every fixture teardown; `test_shutdown.py` | 0003 |
| S5MP greeting, `LOGIN`, 3 failures, long line, `-ERR STATE` | FR-052, NFR-014 | `test_mgmt.py` | 0005 |
| `USER DEL` closes the user's sessions | FR-032 | `test_mgmt.py` | 0004 |

**Definition of done mapping** (`docs/specs/README.md`):

| Item | Checked by |
|---|---|
| 1. Cited IDs covered by a red-first test at the named seam | reviewer, against the spec's test plan; CI runs the tests |
| 2. `make`, `make test`, `make asan`, `make format-check` pass; CI green on Linux and macOS | `build-test (ubuntu-latest)`, `build-test (macos-latest)`, `static` and every other `ci.yml` job, all required by branch protection |
| 3. `nio-review` with no open findings | PR author runs the skill; findings listed in the PR |
| 4. `/code-review` found nothing blocking | PR author runs the skill |
| 5. Spec, RFC, extras, extensions, ADR updated | reviewer |
| 6. No dead code, TODOs, commented-out code or warnings | `-Werror` in every job; `make lint`; reviewer |

**Lab:** none; 0006 owns lab scenarios.
