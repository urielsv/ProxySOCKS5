"""Shutdown drains the access log, a second signal skips it, and a busy port exits 1."""

import os
import signal
import socket
import subprocess
import time
from pathlib import Path

from harness.client import budget, connected
from harness.mgmt import apply_settings
from harness.proxy import ProxyProcess, time_scale
from harness.socks5 import auth, connect_ipv4, connect_name, greeting, read_reply


def _binary() -> str:
    configured = os.environ.get("SOCKS5D")
    if configured:
        return configured
    return str(Path(__file__).resolve().parents[2] / "bin" / "socks5d")


def _recv(sock, n: int) -> bytes:
    sock.settimeout(budget())
    data = bytearray()
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            break
        data.extend(chunk)
    return bytes(data)


def _pending_log(proxy: ProxyProcess) -> None:
    with connected(proxy) as sock:
        sock.settimeout(budget())
        sock.sendall(greeting(b"\x02"))
        assert sock.recv(2) == b"\x05\x02"
        sock.sendall(auth(b"user", b"wrong-password"))
        assert sock.recv(2) == b"\x01\x01"


def _listener_closed(proxy: ProxyProcess) -> bool:
    try:
        with socket.create_connection(proxy.socks, 0.2):
            return False
    except OSError:
        return True


def _stage(proxy: ProxyProcess, payload: bytes) -> socket.socket:
    user, password = proxy.user
    sock = connected(proxy)
    sock.settimeout(budget())
    message = greeting(b"\x02") + auth(user.encode(), password.encode()) + payload
    sock.sendall(message)
    return sock


# FR-012
def test_sigterm_busy(echo):
    proxy = ProxyProcess()
    held = []
    try:
        proxy.start(5 * time_scale())
        apply_settings(
            proxy.mgmt,
            proxy.admin,
            {"connect-timeout": "30", "resolve-timeout": "30", "allow-loopback": "on"},
        )
        user, password = proxy.user
        bare = connected(proxy)
        held.append(bare)
        greeting_only = connected(proxy)
        greeting_only.settimeout(budget())
        greeting_only.sendall(greeting(b"\x02"))
        assert greeting_only.recv(2) == b"\x05\x02"
        held.append(greeting_only)
        logged_in = connected(proxy)
        logged_in.settimeout(budget())
        logged_in.sendall(greeting(b"\x02") + auth(user.encode(), password.encode()))
        assert _recv(logged_in, 4) == b"\x05\x02\x01\x00"
        held.append(logged_in)
        held.append(_stage(proxy, connect_name(b"no-such.invalid", 80)))
        held.append(_stage(proxy, connect_ipv4("192.0.2.1", 80)))
        host, port = echo.address
        relay = _stage(proxy, connect_ipv4(host, port))
        assert _recv(relay, 4) == b"\x05\x02\x01\x00"
        assert read_reply(relay, budget()).rep == 0
        held.append(relay)
        time.sleep(0.2)
        proxy.stop()
    finally:
        for sock in held:
            sock.close()
        if proxy.poll() is None:
            proxy.stop()


# FR-012
def test_second_signal():
    skipped = ProxyProcess()
    skipped.block_stdout = True
    bounded = ProxyProcess()
    bounded.block_stdout = True
    try:
        skipped.start(5 * time_scale())
        _pending_log(skipped)
        started = time.monotonic()
        os.killpg(skipped.pid, signal.SIGTERM)
        deadline = time.monotonic() + budget(1)
        while not _listener_closed(skipped) and time.monotonic() < deadline:
            time.sleep(0.02)
        assert skipped.poll() is None
        os.killpg(skipped.pid, signal.SIGTERM)
        while skipped.poll() is None and time.monotonic() - started < 1.5:
            time.sleep(0.02)
        assert skipped.poll() == 0
        assert time.monotonic() - started < 1.5

        bounded.start(5 * time_scale())
        _pending_log(bounded)
        started = time.monotonic()
        os.killpg(bounded.pid, signal.SIGTERM)
        while bounded.poll() is None and time.monotonic() - started < 5:
            time.sleep(0.05)
        elapsed = time.monotonic() - started
        assert bounded.poll() == 0
        assert 1.5 <= elapsed <= 4
    finally:
        for proxy in (skipped, bounded):
            if proxy.poll() is None:
                proxy.stop()
            else:
                proxy.stop()


# NFR-019, criterion 54
def test_port_in_use():
    held = socket.socket()
    held.bind(("127.0.0.1", 0))
    held.listen(1)
    port = held.getsockname()[1]
    management = socket.socket()
    management.bind(("127.0.0.1", 0))
    mgmt_port = management.getsockname()[1]
    management.close()
    command = [
        _binary(),
        "-l", "127.0.0.1", "-p", str(port),
        "-L", "127.0.0.1", "-P", str(mgmt_port),
        "-u", "user:ordinary",
        "-a", "admin:password",
    ]
    proc = subprocess.Popen(
        command,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
    )
    try:
        try:
            _, err = proc.communicate(timeout=budget(3))
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise AssertionError("proxy stayed up with its SOCKS port already bound") from None
        text = err.decode(errors="replace")
        assert proc.returncode == 1
        assert "Address already in use" in text or "EADDRINUSE" in text
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(5)
        held.close()
