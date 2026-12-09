"""Chunked sends and deadline-bounded reads for conformance tests."""

import errno
import random
import socket
import time
from enum import Enum, auto


class Mode(Enum):
    WHOLE = auto()
    BYTE = auto()
    RANDOM = auto()
    PIPELINED = auto()


class Close(Enum):
    FIN = auto()
    RST = auto()
    OPEN = auto()


def send_chunked(sock: socket.socket, data: bytes, mode: Mode, rng: random.Random) -> None:
    """Send bytes in the chosen mode. PIPELINED receives concatenated messages."""
    if mode is Mode.WHOLE:
        sock.sendall(data)
        return
    if mode is Mode.PIPELINED:
        sent = sock.send(data)
        if sent != len(data):
            raise OSError(f"Pipelined write sent {sent} of {len(data)} bytes")
        return
    if mode is Mode.BYTE:
        if sock.family in (socket.AF_INET, socket.AF_INET6):
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for index in range(len(data)):
            if index:
                time.sleep(0.002)
            sock.sendall(data[index : index + 1])
        return
    if mode is not Mode.RANDOM:
        raise ValueError(f"Unsupported chunking mode: {mode!r}")
    offset = 0
    while offset < len(data):
        end = offset + rng.randint(1, min(32, len(data) - offset))
        sock.sendall(data[offset:end])
        offset = end


def recv_exact(sock: socket.socket, n: int, timeout: float) -> bytes:
    """Read n bytes under one deadline and leave later bytes in the socket."""
    if n < 0:
        raise ValueError("Read length must be non-negative")
    deadline = time.monotonic() + timeout
    previous_timeout = sock.gettimeout()
    data = bytearray()
    try:
        while len(data) < n:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise socket.timeout("Timed out reading exact bytes")
            sock.settimeout(remaining)
            chunk = sock.recv(n - len(data))
            if not chunk:
                raise EOFError(f"Connection closed after {len(data)} bytes, expected {n}")
            data.extend(chunk)
    finally:
        sock.settimeout(previous_timeout)
    return bytes(data)


def wait_close(sock: socket.socket, timeout: float, drain: bool = True) -> Close:
    """Wait for FIN or RST. Without draining, buffered data leaves the result OPEN."""
    deadline = time.monotonic() + timeout
    previous_timeout = sock.gettimeout()
    try:
        while (remaining := deadline - time.monotonic()) > 0:
            sock.settimeout(remaining)
            try:
                if not sock.recv(4096 if drain else 1, 0 if drain else socket.MSG_PEEK):
                    return Close.FIN
            except socket.timeout:
                return Close.OPEN
            except OSError as error:
                if error.errno == errno.ECONNRESET:
                    return Close.RST
                raise
            if not drain:
                return Close.OPEN
        return Close.OPEN
    finally:
        sock.settimeout(previous_timeout)
