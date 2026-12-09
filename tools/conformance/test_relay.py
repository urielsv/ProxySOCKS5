"""Relay is transparent, and one stuck session does not stall another (FR-014, NFR-006)."""

import socket

from harness.chunking import Close, Mode, recv_exact, wait_close
from harness.client import budget, connected, login, record_count, wait_records
from harness.socks5 import connect_ipv4, read_reply


def _connect(proxy, address, rng):
    host, port = address
    sock = connected(proxy)
    login(sock, proxy, Mode.WHOLE, rng)
    sock.sendall(connect_ipv4(host, port))
    assert read_reply(sock, budget()).rep == 0
    return sock


# FR-014
def test_echo_both_ways(proxy, echo, rng):
    before = record_count(proxy)
    payload = bytes(range(256)) * 200
    with _connect(proxy, echo.address, rng) as sock:
        sock.sendall(payload)
        assert recv_exact(sock, len(payload), budget(5)) == payload
        sock.shutdown(socket.SHUT_WR)
        assert sock.recv(1) == b""
    record = " ".join(wait_records(proxy, before))
    assert f" {len(payload)} {len(payload)} " in record


# FR-014
def test_half_close(proxy, echo, rng):
    before = record_count(proxy)
    with _connect(proxy, echo.address, rng) as sock:
        sock.sendall(b"ping")
        assert sock.recv(4) == b"ping"
        sock.shutdown(socket.SHUT_WR)
        assert sock.recv(16) == b""
    record = " ".join(wait_records(proxy, before))
    assert " 4 4 " in record


# NFR-006, NFR-007
def test_silent_destination(proxy, silent, echo, rng):
    blocked = _connect(proxy, silent.address, rng)
    blocked.settimeout(0.2)
    stalled = False
    sent = 0
    blob = b"x" * 65536
    try:
        for _ in range(64):
            try:
                sent += blocked.send(blob)
            except socket.timeout:
                stalled = True
                break
        assert stalled and sent < 8 * 1024 * 1024
        with _connect(proxy, echo.address, rng) as other:
            other.sendall(b"pong")
            assert recv_exact(other, 4, budget()) == b"pong"
    finally:
        blocked.close()


# FR-014
def test_destination_reset(proxy, reset, rng):
    try:
        sock = _connect(proxy, reset.address, rng)
    except (ConnectionResetError, EOFError, socket.timeout):
        return
    try:
        assert wait_close(sock, budget()) in (Close.FIN, Close.RST)
    finally:
        sock.close()
