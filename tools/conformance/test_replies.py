"""SOCKS5 reply codes (FR-007, FR-008, FR-013, FR-015)."""

import socket

import pytest

from harness.chunking import Mode
from harness.client import budget, connected, expect_failure, finished, login, send_request
from harness.mocks import refused_port
from harness.socks5 import connect_ipv4, connect_ipv6, connect_name, read_reply, request


def _open(proxy, mode, rng, payload):
    sock = connected(proxy)
    login(sock, proxy, mode, rng)
    send_request(sock, payload, mode, rng)
    return sock


def _fail(proxy, mode, rng, payload, code) -> None:
    with _open(proxy, mode, rng, payload) as sock:
        expect_failure(sock, code)
        finished(sock)


@pytest.fixture
def denied(proxy_with):
    return proxy_with({"resolve-timeout": "2"})


@pytest.fixture
def fast_connect(proxy_with):
    return proxy_with({"connect-timeout": "1", "handshake-timeout": "30"})


# FR-008
@pytest.mark.parametrize("mode", list(Mode))
@pytest.mark.parametrize("cmd", [0x02, 0x03, 0x09])
def test_cmd(proxy, mode, rng, cmd):
    payload = request(cmd, 1, socket.inet_aton("1.2.3.4"), 80)
    _fail(proxy, mode, rng, payload, 0x07)


# FR-007
@pytest.mark.parametrize("mode", list(Mode))
def test_unknown_atyp(proxy, mode, rng):
    _fail(proxy, mode, rng, b"\x05\x01\x00\xff", 0x08)


# FR-007
@pytest.mark.parametrize("mode", list(Mode))
def test_cmd_and_atyp(proxy, mode, rng):
    """Parsing stops at an unknown ATYP, so the command is not answered as 0x07."""
    _fail(proxy, mode, rng, b"\x05\x02\x00\xff", 0x08)


# FR-015
@pytest.mark.parametrize("mode", list(Mode))
@pytest.mark.parametrize(
    "code",
    [0x01, 0x02, 0x04, 0x05, 0x06, 0x07, 0x08],
)
def test_failure_length(proxy, denied, fast_connect, mode, rng, code):
    if code == 0x05:
        payload = connect_ipv4(*refused_port(socket.AF_INET))
        _fail(proxy, mode, rng, payload, code)
        return
    payloads = {
        0x01: connect_ipv4("0.0.0.0", 80),
        0x02: connect_ipv4("127.0.0.1", 9),
        0x04: connect_name(b"no-such.invalid", 80),
        0x06: connect_ipv4("192.0.2.1", 80),
        0x07: request(2, 1, socket.inet_aton("1.2.3.4"), 80),
        0x08: b"\x05\x01\x00\xff",
    }
    target = fast_connect if code == 0x06 else denied
    _fail(target, mode, rng, payloads[code], code)


# FR-015
def test_rsv_zero(proxy, echo, rng):
    host, port = echo.address
    with connected(proxy) as sock:
        login(sock, proxy, Mode.WHOLE, rng)
        send_request(sock, connect_ipv4(host, port), Mode.WHOLE, rng)
        reply = read_reply(sock, budget())
        assert reply.rep == 0 and reply.rsv == 0 and reply.atyp == 1
        assert len(reply.addr) == 4 and reply.port != 0


# FR-015
def test_bnd_v4(proxy, echo, rng):
    host, port = echo.address
    with connected(proxy) as sock:
        login(sock, proxy, Mode.WHOLE, rng)
        send_request(sock, connect_ipv4(host, port), Mode.WHOLE, rng)
        reply = read_reply(sock, budget())
        assert reply.rep == 0 and reply.atyp == 1 and len(reply.addr) == 4
        assert reply.port != 0


# FR-015
def test_bnd_v6(proxy, echo_v6, rng):
    host, port = echo_v6.address
    with connected(proxy) as sock:
        login(sock, proxy, Mode.WHOLE, rng)
        send_request(sock, connect_ipv6(host, port), Mode.WHOLE, rng)
        reply = read_reply(sock, budget())
        assert reply.rep == 0 and reply.atyp == 4 and len(reply.addr) == 16
        assert reply.port != 0


_LOOPBACK = [
    ("v4", lambda proxy: connect_ipv4("127.0.0.1", 9)),
    ("octets", lambda proxy: connect_ipv4("127.1.2.3", 9)),
    ("v6", lambda proxy: connect_ipv6("::1", 9)),
    ("mapped", lambda proxy: connect_ipv6("::ffff:127.0.0.1", 9)),
    ("localhost", lambda proxy: connect_name(b"localhost", 9)),
    ("mgmt", lambda proxy: connect_ipv4("127.0.0.1", proxy.mgmt[1])),
]


# FR-013
@pytest.mark.parametrize("mode", list(Mode))
@pytest.mark.parametrize("name,build", _LOOPBACK, ids=[item[0] for item in _LOOPBACK])
def test_loopback_denied(denied, mode, rng, name, build):
    del name
    _fail(denied, mode, rng, build(denied), 0x02)


# FR-013
def test_loopback_allowed(proxy, echo, rng):
    host, port = echo.address
    with connected(proxy) as sock:
        login(sock, proxy, Mode.WHOLE, rng)
        send_request(sock, connect_ipv4(host, port), Mode.WHOLE, rng)
        assert read_reply(sock, budget()).rep == 0


# FR-013
@pytest.mark.parametrize("mode", list(Mode))
def test_loopback_literal_in_name(denied, mode, rng):
    _fail(denied, mode, rng, connect_name(b"127.0.0.1", 9), 0x02)


# FR-013, FR-016
@pytest.mark.parametrize("mode", list(Mode))
def test_short_loopback_name(denied, mode, rng):
    with _open(denied, mode, rng, connect_name(b"127.1", 9)) as sock:
        reply = read_reply(sock, budget())
        assert reply.rep in (0x02, 0x04)
        assert (reply.atyp, reply.addr, reply.port) == (1, b"\x00\x00\x00\x00", 0)
        finished(sock)


# FR-007
@pytest.mark.parametrize("mode", list(Mode))
def test_refused(proxy, mode, rng):
    host, port = refused_port(socket.AF_INET)
    _fail(proxy, mode, rng, connect_ipv4(host, port), 0x05)


# FR-007
@pytest.mark.parametrize("mode", list(Mode))
def test_unresolvable(denied, mode, rng):
    _fail(denied, mode, rng, connect_name(b"no-such.invalid", 80), 0x04)


# FR-007, NFR-008
@pytest.mark.parametrize("mode", list(Mode))
def test_timeout(fast_connect, mode, rng):
    _fail(fast_connect, mode, rng, connect_ipv4("192.0.2.1", 80), 0x06)
