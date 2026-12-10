# SOCKS5 conformance tests

The harness self-tests run against in-process loopback destinations. They can run before the SOCKS5 listener and management session are implemented.

## Run

From the repository root with Python 3.10 or newer:

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r tools/conformance/requirements.txt
make conformance
make conformance PROFILE=asan
```

The target builds both C programs for the selected profile and passes their paths to pytest as `SOCKS5D` and `SOCKS5CTL`. It passes `WRAPPER` as `SOCKS5D_WRAPPER` and inherits the profile's sanitizer options. When `WRAPPER` contains valgrind it sets `CONFORMANCE_TIME_SCALE` to 10, which stretches how long a proxy may take to accept connections.

`proxy` is a session fixture: a `socks5d` with `allow-loopback on`. `proxy_with(settings)` is the same proxy cached per settings dict; tests must not change it. `fresh_proxy` is a new process for a test that changes settings or users, or kills sessions. Teardown sends `SIGTERM` and fails the test unless the process exits 0 within 10 seconds and stderr has no sanitizer or valgrind report.

`test_mgmt_rfc_examples.py` reads the `text` blocks of S5MP/1 §3.1 and §7 from `docs/rfc/s5mp-v1.md` and replays them against a proxy seeded as the example says: `C:` lines are sent, `S:` lines compared byte for byte, except the version token and access records, which must match the ADR-0010 fields with the same username and outcome (FR-051). Editing an example in the RFC changes this test.

`test_ctl.py` checks one-shot `socks5ctl` commands over IPv4 and IPv6, credential precedence, password operands, output and exit codes (FR-053, FR-055, NFR-011, NFR-013, NFR-019, NFR-020).

The pytest report header prints `CONFORMANCE_SEED`. Set it to replay a run with the same random input and chunk boundaries.

```sh
CONFORMANCE_SEED=26 make conformance
```

Missing pytest or an unavailable IPv4 or IPv6 loopback port fails the run. `e2e/test_clients.py` needs `curl` and fails, rather than skips, when it is absent.

## Add a case

- Put protocol cases in `tools/conformance/test_*.py` and cite the relevant requirement IDs.
- Use `harness.socks5` for wire messages and exact reply parsing. Use `harness.chunking` and the `rng` fixture to exercise whole, byte-by-byte, random, and pipelined sends. For pipelining, concatenate the handshake messages before sending.
- Use the `echo`, `sink`, `source`, `silent`, or `reset` fixture for IPv4. Append `_v6` for IPv6. The fixtures close peers and release listening ports at teardown. Use `refused_port` for a loopback connection expected to be refused.
- Check the coverage matrix below for the owning spec and intended case.

## Coverage

The cases below are assigned to their owning specs. This task adds the harness and its self-tests. The [test plan](../../docs/specs/0001-build-ci-and-test-harness/design.md#test-plan) tracks the full suite.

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
| 1 MiB file via `curl --socks5-hostname` and `--socks5`, SHA-256, `socks5ctl` commands | FR-005, FR-006, FR-042, FR-053 | `e2e/test_clients.py` | 0001 |
| S5MP greeting, `LOGIN`, 3 failures, long line, `-ERR STATE` | FR-052, NFR-014 | `test_mgmt.py` | 0005 |
| `USER DEL` closes the user's sessions | FR-032 | `test_mgmt.py` | 0004 |
| S5MP/1 examples replayed (§3.1, §7) | FR-051 | `test_mgmt_rfc_examples.py` | 0005 |
