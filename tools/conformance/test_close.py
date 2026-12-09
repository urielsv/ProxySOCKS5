"""A failure reply is delivered, then a FIN, including when the client does not read (FR-015)."""

import socket
import time

from harness.chunking import Close, Mode, wait_close
from harness.client import budget, connected, login
from harness.proxy import time_scale
from harness.socks5 import read_reply, request


def _unsupported() -> bytes:
    return request(2, 1, socket.inet_aton("1.2.3.4"), 80)


# FR-015
def test_reply_survives_unread_input(proxy, rng):
    with connected(proxy) as sock:
        login(sock, proxy, Mode.WHOLE, rng)
        sock.sendall(_unsupported() + b"x" * 4096)
        reply = read_reply(sock, budget())
        assert reply.rep == 0x07 and reply.rsv == 0
        assert wait_close(sock, budget()) is Close.FIN


# FR-015
def test_linger_cap(proxy, rng):
    sock = connected(proxy)
    try:
        login(sock, proxy, Mode.WHOLE, rng)
        sock.sendall(_unsupported())
        started = time.monotonic()
        assert wait_close(sock, 15 * time_scale()) is Close.FIN
        assert time.monotonic() - started < 15 * time_scale()
    finally:
        sock.close()
