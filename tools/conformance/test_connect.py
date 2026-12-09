"""Authenticated CONNECT to an echo destination (FR-003, FR-004, FR-015)."""

import socket

import pytest

from harness.chunking import Mode, recv_exact, send_chunked
from harness.proxy import time_scale
from harness.socks5 import auth, connect_ipv4, connect_ipv6, greeting, read_reply


def _handshake(sock, mode, rng, user, password, requested, timeout):
    parts = [greeting(b"\x02"), auth(user.encode(), password.encode()), requested]
    if mode is Mode.PIPELINED:
        send_chunked(sock, b"".join(parts), mode, rng)
    else:
        send_chunked(sock, parts[0], mode, rng)
    assert recv_exact(sock, 2, timeout) == b"\x05\x02"
    if mode is not Mode.PIPELINED:
        send_chunked(sock, parts[1], mode, rng)
    assert recv_exact(sock, 2, timeout) == b"\x01\x00"
    if mode is not Mode.PIPELINED:
        send_chunked(sock, parts[2], mode, rng)
    return read_reply(sock, timeout)


# FR-003, FR-004, FR-015
@pytest.mark.parametrize("mode", list(Mode))
@pytest.mark.parametrize("destination", ["echo", "echo_v6"])
def test_connect_echoes_a_payload(proxy, destination, mode, rng, request):
    mock = request.getfixturevalue(destination)
    host, port = mock.address[0], mock.address[1]
    requested = connect_ipv6(host, port) if ":" in host else connect_ipv4(host, port)
    timeout = 5 * time_scale()
    payload = bytes(index % 251 for index in range(64 * 1024))
    with socket.create_connection(proxy.socks, timeout=timeout) as client:
        reply = _handshake(client, mode, rng, *proxy.user, requested, timeout)
        assert (reply.ver, reply.rep, reply.rsv) == (5, 0, 0)
        assert reply.atyp == (4 if ":" in host else 1)
        assert len(reply.addr) == (16 if reply.atyp == 4 else 4)
        assert reply.port != 0
        client.sendall(payload)
        assert recv_exact(client, len(payload), timeout) == payload


# FR-012
def test_fresh_proxy_accepts_both_ports(fresh_proxy):
    for address in (fresh_proxy.socks, fresh_proxy.mgmt):
        with socket.create_connection(address, timeout=2):
            pass
