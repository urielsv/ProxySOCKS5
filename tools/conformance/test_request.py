"""SOCKS5 request validation (FR-011, FR-016)."""

import pytest

from harness.chunking import Mode
from harness.client import (
    budget,
    connected,
    expect_failure,
    finished,
    login,
    metric,
    record_count,
    send_request,
    wait_records,
)
from harness.socks5 import connect_ipv4, connect_ipv6, connect_name, read_reply, request

_INVALID = [
    ("empty", connect_name(b"", 80)),
    ("nul", connect_name(b"a\x00b", 80)),
    ("space", connect_name(b"a b", 80)),
    ("del", connect_name(b"a\x7fb", 80)),
    ("0x80", connect_name(bytes((0x80,)), 80)),
    ("0xff", connect_name(bytes((0xFF,)), 80)),
    ("port0-v4", connect_ipv4("1.2.3.4", 0)),
    ("port0-v6", connect_ipv6("2001:db8::1", 0)),
    ("port0-name", connect_name(b"example", 0)),
    ("unspec-v4", connect_ipv4("0.0.0.0", 80)),
    ("unspec-v6", connect_ipv6("::", 80)),
    ("unspec-mapped", connect_ipv6("::ffff:0.0.0.0", 80)),
    ("unspec-name", connect_name(b"0.0.0.0", 80)),
    ("dot", connect_name(b".", 80)),
]


def _reject(proxy, mode, rng, payload, code=1) -> None:
    with connected(proxy) as sock:
        login(sock, proxy, mode, rng)
        send_request(sock, payload, mode, rng)
        expect_failure(sock, code)
        finished(sock)


# FR-016
@pytest.mark.parametrize("mode", list(Mode))
@pytest.mark.parametrize("name,payload", _INVALID, ids=[item[0] for item in _INVALID])
def test_invalid_dest(proxy, mode, rng, name, payload):
    del name
    _reject(proxy, mode, rng, payload)


# FR-016
@pytest.mark.parametrize("mode", list(Mode))
def test_trailing_dot(proxy_with, mode, rng):
    proxy = proxy_with({"resolve-timeout": "2", "allow-loopback": "on"})
    before = record_count(proxy)
    _reject(proxy, mode, rng, connect_name(b"no-such.invalid.", 80), code=4)
    assert "no-such.invalid." in " ".join(wait_records(proxy, before))


# FR-016
@pytest.mark.parametrize("mode", list(Mode))
def test_literal_in_name(proxy, echo, mode, rng):
    before = metric(proxy, "resolve_total")
    host, port = echo.address
    with connected(proxy) as sock:
        login(sock, proxy, mode, rng)
        send_request(sock, connect_name(host.encode(), port), mode, rng)
        assert read_reply(sock, budget()).rep == 0
    assert metric(proxy, "resolve_total") == before


# FR-011
@pytest.mark.parametrize("mode", list(Mode))
def test_bad_version(proxy, mode, rng):
    _reject(proxy, mode, rng, b"\x04\x01\x00\x01" + b"\x00" * 4 + b"\x00\x50")


# FR-011
@pytest.mark.parametrize("mode", list(Mode))
def test_rsv(proxy, mode, rng):
    _reject(proxy, mode, rng, request(1, 1, bytes((1, 2, 3, 4)), 80, rsv=1))
