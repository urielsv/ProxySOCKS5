"""Replay the examples of docs/rfc/s5mp-v1.md against a running proxy (FR-051, 0005 criterion 56)."""

import re
import socket
import time
from pathlib import Path

import pytest

from harness.chunking import Mode, recv_exact
from harness.client import authenticate, budget, choose_method, connected, finished, wait_records
from harness.mgmt import apply_settings
from harness.proxy import ProxyProcess, time_scale
from harness.socks5 import connect_ipv4, read_reply

RFC = Path(__file__).resolve().parents[2] / "docs" / "rfc" / "s5mp-v1.md"

# ADR-0010: timestamp, username, client, requested, connected, outcome, bytes up, bytes down, duration.
RECORD = re.compile(
    rb"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ (\S+) \S+:\d+ (?:-|\S+:\d+) (?:-|\S+:\d+) "
    rb"(0x0[0-8]|-|auth-fail) \d+ \d+ \d+\.\d{3}"
)


def _text_block(heading: str) -> list[str]:
    """The first ```text block after the heading line, one entry per line."""
    lines = RFC.read_text().splitlines()
    start = lines.index(heading)
    opening = lines.index("```text", start)
    closing = lines.index("```", opening + 1)
    return lines[opening + 1 : closing]


class _Session:
    def __init__(self, sock: socket.socket):
        self._sock = sock
        self._buf = b""

    def send(self, line: str) -> None:
        self._sock.sendall(line.encode() + b"\r\n")

    def receive(self) -> bytes:
        deadline = time.monotonic() + budget()
        while b"\r\n" not in self._buf:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"no reply line after {self._buf!r}")
            self._sock.settimeout(remaining)
            chunk = self._sock.recv(4096)
            if not chunk:
                raise EOFError(f"connection closed after {self._buf!r}")
            self._buf += chunk
        line, self._buf = self._buf.split(b"\r\n", 1)
        return line


def _expect(expected: str, actual: bytes, greeting: bool) -> None:
    want = expected.encode()
    if greeting:
        # The version token is the build's PROJECT_VERSION.
        want_tokens, got_tokens = want.split(b" "), actual.split(b" ")
        assert len(got_tokens) == len(want_tokens), actual
        del want_tokens[2], got_tokens[2]
        assert got_tokens == want_tokens, actual
        return
    record = RECORD.fullmatch(want)
    if record is not None:
        got = RECORD.fullmatch(actual)
        assert got is not None, actual
        assert got.groups() == record.groups(), actual
        return
    assert actual == want


@pytest.fixture
def example_proxy(echo):
    """The proxy of the §7 narrative: root and alice seeded, one relay by alice, mallory refused."""
    proc = ProxyProcess()
    proc.admin = ("root", "s3cret pass")
    proc.user = ("alice", "wonderland")
    try:
        proc.start(5 * time_scale())
        apply_settings(proc.mgmt, proc.admin, {"allow-loopback": "on"})

        with connected(proc) as sock:
            assert choose_method(sock, b"\x02", Mode.WHOLE, None) == b"\x05\x02"
            assert authenticate(sock, b"alice", b"wonderland", Mode.WHOLE, None) == b"\x01\x00"
            sock.sendall(connect_ipv4(*echo.address))
            assert read_reply(sock, budget()).rep == 0
            sock.sendall(b"ping")
            assert recv_exact(sock, 4, budget()) == b"ping"
            sock.shutdown(socket.SHUT_WR)
            finished(sock)
        wait_records(proc, 0)

        with connected(proc) as sock:
            assert choose_method(sock, b"\x02", Mode.WHOLE, None) == b"\x05\x02"
            assert authenticate(sock, b"mallory", b"guess", Mode.WHOLE, None) == b"\x01\x01"
        wait_records(proc, 1)
        yield proc
    finally:
        proc.stop()


# FR-052
def test_greeting_section_3_1(proxy):
    (template,) = _text_block("### 3.1 Greeting")
    with socket.create_connection(proxy.mgmt, budget()) as sock:
        _expect(template, _Session(sock).receive(), greeting=True)


# FR-051
def test_example_section_7(example_proxy):
    script = _text_block("## 7. Example")
    assert script and all(line[:3] in ("S: ", "C: ") for line in script), script
    with socket.create_connection(example_proxy.mgmt, budget()) as sock:
        session = _Session(sock)
        for index, line in enumerate(script):
            role, text = line[:2], line[3:]
            if role == "C:":
                session.send(text)
            else:
                _expect(text, session.receive(), greeting=index == 0)
