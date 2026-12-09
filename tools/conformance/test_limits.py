"""Admission limits: max-clients and a descriptor pause that does not spin (NFR-009, NFR-010)."""

import socket
import subprocess
import time

from harness.chunking import recv_exact
from harness.client import budget, connected, metric
from harness.proxy import ProxyProcess, time_scale
from harness.socks5 import greeting


def _cpu_seconds(pid: int) -> float:
    raw = subprocess.check_output(["ps", "-p", str(pid), "-o", "time="], text=True).strip()
    parts = [float(part) for part in raw.split(":")]
    total = parts[-1]
    if len(parts) > 1:
        total += 60 * parts[-2]
    if len(parts) > 2:
        total += 3600 * parts[-3]
    return total


# NFR-009
def test_max_clients(proxy_with):
    proxy = proxy_with({"max-clients": "2", "allow-loopback": "on"})
    held = [connected(proxy), connected(proxy)]
    try:
        deadline = time.monotonic() + budget(2)
        while metric(proxy, "sessions_current") < 2 and time.monotonic() < deadline:
            time.sleep(0.02)
        assert metric(proxy, "sessions_current") == 2
        before = metric(proxy, "sessions_rejected_max_clients")
        try:
            with socket.create_connection(proxy.socks, budget()) as extra:
                extra.settimeout(budget())
                assert extra.recv(16) == b""
        except ConnectionError:
            pass
        assert metric(proxy, "sessions_rejected_max_clients") == before + 1
        assert metric(proxy, "sessions_current") == 2
    finally:
        for sock in held:
            sock.close()


# NFR-010
def test_emfile():
    proxy = ProxyProcess()
    proxy.nofile = 64
    held = []
    try:
        proxy.start(5 * time_scale())
        deadline = time.monotonic() + budget(5)
        while "paused after accept error" not in proxy.stderr() and time.monotonic() < deadline:
            try:
                held.append(socket.create_connection(proxy.socks, budget()))
            except OSError:
                time.sleep(0.05)
        assert "paused after accept error" in proxy.stderr()
        before = _cpu_seconds(proxy.pid)
        time.sleep(0.5)
        assert _cpu_seconds(proxy.pid) - before < 0.25
        for sock in held:
            sock.close()
        held.clear()
        resumed = time.monotonic() + budget(3)
        while time.monotonic() < resumed:
            try:
                with connected(proxy) as sock:
                    sock.sendall(greeting(b"\x02"))
                    assert recv_exact(sock, 2, budget()) == b"\x05\x02"
                    return
            except OSError:
                time.sleep(0.05)
        raise AssertionError("listener did not resume after sessions closed")
    finally:
        for sock in held:
            sock.close()
        proxy.stop()
