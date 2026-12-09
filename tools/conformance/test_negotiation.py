"""SOCKS5 method negotiation (FR-009, FR-011)."""

import socket

import pytest

from harness.chunking import Mode, recv_exact, send_chunked
from harness.client import budget, choose_method, connected, finished
from harness.socks5 import auth, connect_ipv4, greeting, read_reply


@pytest.fixture
def noauth_proxy(proxy_with):
    return proxy_with({"no-auth": "on", "allow-loopback": "on"})


# FR-009
@pytest.mark.parametrize("mode", list(Mode))
def test_nmethods_zero(proxy, mode, rng):
    with connected(proxy) as sock:
        assert choose_method(sock, b"", mode, rng) == b"\x05\xff"
        finished(sock)


# FR-009
@pytest.mark.parametrize("mode", list(Mode))
def test_only_noauth_offered(proxy, mode, rng):
    with connected(proxy) as sock:
        assert choose_method(sock, b"\x00", mode, rng) == b"\x05\xff"
        finished(sock)


# FR-009
@pytest.mark.parametrize(
    "methods,noauth,chosen",
    [
        pytest.param(b"\x00\x02", True, 0x02, id="00-02-noauth-on"),
        pytest.param(b"\x02\x00", False, 0x02, id="02-00-noauth-off"),
        pytest.param(b"\x00", True, 0x00, id="00-noauth-on"),
        pytest.param(b"\x02", False, 0x02, id="02-only"),
    ],
)
@pytest.mark.parametrize("mode", list(Mode))
def test_method_choice(proxy, noauth_proxy, mode, rng, methods, noauth, chosen):
    target = noauth_proxy if noauth else proxy
    with connected(target) as sock:
        assert choose_method(sock, methods, mode, rng) == bytes((5, chosen))
        if chosen == 0xFF:
            finished(sock)


# FR-009
@pytest.mark.parametrize("mode", list(Mode))
def test_noauth_when_it_is_the_only_method(noauth_proxy, mode, rng):
    with connected(noauth_proxy) as sock:
        assert choose_method(sock, b"\x00", mode, rng) == b"\x05\x00"


# FR-011
@pytest.mark.parametrize("mode", list(Mode))
def test_bad_version(proxy, mode, rng):
    with connected(proxy) as sock:
        send_chunked(sock, b"\x04\x01\x00", mode, rng)
        assert recv_exact(sock, 2, budget()) == b"\x05\xff"
        finished(sock)


# FR-011
def test_eof_before_the_greeting_is_complete(proxy):
    with connected(proxy) as sock:
        sock.sendall(b"\x05")
        sock.shutdown(socket.SHUT_WR)
        assert recv_exact(sock, 2, budget()) == b"\x05\xff"
        finished(sock)


# FR-011
def test_close_before_any_byte_writes_nothing(proxy):
    with connected(proxy) as sock:
        sock.shutdown(socket.SHUT_WR)
        assert sock.recv(16) == b""


# FR-011, NFR-003
def test_pipelined(proxy, echo, rng):
    user, password = proxy.user
    message = greeting(b"\x02") + auth(user.encode(), password.encode())
    message += connect_ipv4(*echo.address[:2]) + b"ping"
    with connected(proxy) as sock:
        send_chunked(sock, message, Mode.PIPELINED, rng)
        assert recv_exact(sock, 2, budget()) == b"\x05\x02"
        assert recv_exact(sock, 2, budget()) == b"\x01\x00"
        assert read_reply(sock, budget()).rep == 0
        assert recv_exact(sock, 4, budget()) == b"ping"
