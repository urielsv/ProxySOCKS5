"""Apply proxy settings through one S5MP/1 management session."""

import socket
import time

from .proxy import time_scale


class _Lines:
    def __init__(self, sock: socket.socket, timeout: float):
        self._sock = sock
        self._timeout = timeout
        self._buf = bytearray()

    def command(self, text: str) -> str:
        self._sock.sendall(text.encode() + b"\r\n")
        reply = self.read_line()
        if not reply.startswith("+OK"):
            raise RuntimeError(reply)
        return reply

    def read_line(self) -> str:
        deadline = time.monotonic() + self._timeout
        while b"\n" not in self._buf:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("timed out waiting for a management reply")
            self._sock.settimeout(remaining)
            chunk = self._sock.recv(256)
            if not chunk:
                raise EOFError("management connection closed")
            self._buf.extend(chunk)
            if len(self._buf) > 1026 and b"\n" not in self._buf:
                raise RuntimeError("management reply exceeds 1024 bytes")
        raw, _, rest = bytes(self._buf).partition(b"\n")
        self._buf = bytearray(rest)
        if raw.endswith(b"\r"):
            raw = raw[:-1]
        return raw.decode("ascii", errors="replace")

    def read_body(self) -> list[str]:
        records = []
        while (record := self.read_line()) != ".":
            if record.startswith("."):
                record = record[1:]
            records.append(record)
            if len(records) > 1000:
                raise RuntimeError("management body exceeds 1000 lines")
        return records


def _one_line(text: str, label: str) -> None:
    if "\r" in text or "\n" in text:
        raise ValueError(f"{label} must be one line")


def apply_settings(addr, admin: tuple[str, str], settings: dict[str, str]) -> None:
    """LOGIN, one SET per item, and QUIT. Raise when the server answers -ERR."""
    user, password = admin
    _one_line(user, "username")
    _one_line(password, "password")
    for name, value in settings.items():
        _one_line(name, "setting name")
        _one_line(value, "setting value")
        if " " in name or " " in value:
            raise ValueError(f"setting {name!r} must be a single token")
    timeout = 5 * time_scale()
    with socket.create_connection(addr, timeout) as sock:
        lines = _Lines(sock, timeout)
        greeting = lines.read_line()
        if not greeting.startswith("+OK S5MP/1"):
            raise RuntimeError(f"management greeting was {greeting!r}")
        lines.command(f"LOGIN {user} {password}")
        for name, value in settings.items():
            lines.command(f"SET {name} {value}")
        lines.command("QUIT")


_BODY_COMMANDS = ("HELP", "METRICS", "USERS", "SETTINGS", "LOG", "CREDS")


def run_commands(addr, admin: tuple[str, str], commands: list[str]) -> list[tuple[str, list[str]]]:
    """LOGIN, run each command, QUIT. Return the status line and body of each command."""
    user, password = admin
    timeout = 5 * time_scale()
    with socket.create_connection(addr, timeout) as sock:
        lines = _Lines(sock, timeout)
        greeting = lines.read_line()
        if not greeting.startswith("+OK S5MP/1"):
            raise RuntimeError(f"management greeting was {greeting!r}")
        lines.command(f"LOGIN {user} {password}")
        replies = []
        for command in commands:
            status = lines.command(command)
            body = lines.read_body() if command.split(" ", 1)[0] in _BODY_COMMANDS else []
            replies.append((status, body))
        lines.command("QUIT")
        return replies
