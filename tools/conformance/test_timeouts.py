"""Handshake and relay idle deadlines (NFR-008)."""

import pytest

from harness.chunking import Mode
from harness.client import budget, connected, login
from harness.socks5 import connect_ipv4, read_reply


@pytest.fixture
def handshake_proxy(proxy_with):
    return proxy_with({"handshake-timeout": "1"})


@pytest.fixture
def idle_proxy(proxy_with):
    return proxy_with(
        {"idle-timeout": "1", "handshake-timeout": "30", "allow-loopback": "on"}
    )


# NFR-008
def test_handshake(handshake_proxy):
    with connected(handshake_proxy) as sock:
        sock.settimeout(budget(4))
        assert sock.recv(16) == b""


# NFR-008
@pytest.mark.parametrize("mode", list(Mode))
def test_idle(idle_proxy, echo, mode, rng):
    host, port = echo.address
    with connected(idle_proxy) as sock:
        login(sock, idle_proxy, mode, rng)
        sock.sendall(connect_ipv4(host, port))
        assert read_reply(sock, budget()).rep == 0
        sock.settimeout(budget(4))
        assert sock.recv(16) == b""
