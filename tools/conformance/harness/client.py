"""Drive one SOCKS5 client through a running proxy."""

import socket
import time

from harness.chunking import Close, recv_exact, send_chunked, wait_close
from harness.mgmt import run_commands
from harness.proxy import time_scale
from harness.socks5 import Reply, auth, greeting, read_reply


def budget(seconds: float = 5) -> float:
    return seconds * time_scale()


def connected(proxy, timeout: float | None = None) -> socket.socket:
    return socket.create_connection(proxy.socks, timeout or budget())


def choose_method(sock, methods: bytes, mode, rng) -> bytes:
    send_chunked(sock, greeting(methods), mode, rng)
    return recv_exact(sock, 2, budget())


def authenticate(sock, user: bytes, password: bytes, mode, rng) -> bytes:
    send_chunked(sock, auth(user, password), mode, rng)
    return recv_exact(sock, 2, budget())


def login(sock, proxy, mode, rng) -> None:
    user, password = proxy.user
    assert choose_method(sock, b"\x02", mode, rng) == b"\x05\x02"
    assert authenticate(sock, user.encode(), password.encode(), mode, rng) == b"\x01\x00"


def send_request(sock, payload: bytes, mode, rng) -> None:
    send_chunked(sock, payload, mode, rng)


def expect_failure(sock, code: int) -> Reply:
    reply = read_reply(sock, budget())
    assert (reply.ver, reply.rep, reply.rsv, reply.atyp) == (5, code, 0, 1)
    assert reply.addr == b"\x00\x00\x00\x00" and reply.port == 0
    return reply


def metric(proxy, name: str) -> int:
    _status, body = run_commands(proxy.mgmt, proxy.admin, ["METRICS"])[0]
    for line in body:
        key, value = line.split(" ", 1)
        if key == name:
            return int(value)
    raise AssertionError(f"{name} missing from {body}")


def record_count(proxy) -> int:
    return len([line for line in proxy.access_log().splitlines() if line])


def wait_records(proxy, previous: int, timeout: float | None = None) -> list[str]:
    deadline = time.monotonic() + (timeout if timeout is not None else budget(2))
    while time.monotonic() < deadline:
        lines = [line for line in proxy.access_log().splitlines() if line]
        if len(lines) > previous:
            return lines[previous:]
        time.sleep(0.02)
    raise AssertionError(f"no new access record in {proxy.access_log()!r}")


def finished(sock) -> None:
    assert wait_close(sock, budget()) is Close.FIN
