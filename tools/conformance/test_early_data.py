"""Bytes that share the request's read are forwarded or dropped (FR-014)."""

import socket

import pytest

from harness.chunking import Mode, recv_exact, send_chunked
from harness.client import budget, connected, expect_failure, finished, login
from harness.socks5 import connect_ipv4, read_reply, request


# FR-014
@pytest.mark.parametrize("mode", list(Mode))
def test_forwarded(proxy, echo, mode, rng):
    host, port = echo.address
    payload = connect_ipv4(host, port) + b"early"
    with connected(proxy) as sock:
        login(sock, proxy, mode, rng)
        send_chunked(sock, payload, mode, rng)
        assert read_reply(sock, budget()).rep == 0
        assert recv_exact(sock, 5, budget()) == b"early"


# FR-014
@pytest.mark.parametrize("mode", list(Mode))
def test_dropped_on_failure(proxy, sink, mode, rng):
    host, port = sink.address
    payload = request(2, 1, socket.inet_aton(host), port) + b"early"
    with connected(proxy) as sock:
        login(sock, proxy, mode, rng)
        send_chunked(sock, payload, mode, rng)
        expect_failure(sock, 0x07)
        finished(sock)
    assert sink.received() == b""
