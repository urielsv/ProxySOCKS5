"""SOCKS5 wire messages for the conformance suite."""

import socket
import time
from dataclasses import dataclass

from .chunking import recv_exact


def greeting(methods: bytes) -> bytes:
    return bytes((5, len(methods))) + methods


def auth(user: bytes, password: bytes, ver: int = 1) -> bytes:
    return bytes((ver, len(user))) + user + bytes((len(password),)) + password


def request(cmd: int, atyp: int, addr: bytes, port: int, rsv: int = 0) -> bytes:
    prefix = bytes((5, cmd, rsv, atyp))
    if atyp == 3:
        prefix += bytes((len(addr),))
    return prefix + addr + port.to_bytes(2, "big")


def connect_ipv4(host: str, port: int) -> bytes:
    return request(1, 1, socket.inet_pton(socket.AF_INET, host), port)


def connect_ipv6(host: str, port: int) -> bytes:
    return request(1, 4, socket.inet_pton(socket.AF_INET6, host), port)


def connect_name(name: bytes, port: int) -> bytes:
    return request(1, 3, name, port)


@dataclass(frozen=True)
class Reply:
    ver: int
    rep: int
    rsv: int
    atyp: int
    addr: bytes
    port: int


def read_reply(sock: socket.socket, timeout: float) -> Reply:
    deadline = time.monotonic() + timeout

    def read(n: int) -> bytes:
        return recv_exact(sock, n, deadline - time.monotonic())

    ver, rep, rsv, atyp = read(4)
    if atyp == 1:
        length = 4
    elif atyp == 3:
        length = read(1)[0]
    elif atyp == 4:
        length = 16
    else:
        raise ValueError(f"Unknown SOCKS5 reply ATYP 0x{atyp:02x}")
    addr = read(length)
    port = int.from_bytes(read(2), "big")
    return Reply(ver, rep, rsv, atyp, addr, port)
