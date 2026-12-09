"""Curl and socks5ctl against a running proxy (FR-005, FR-006, FR-042, FR-053)."""

import hashlib
import http.server
import os
from pathlib import Path
import shutil
import subprocess
import threading

import pytest

from harness.mgmt import apply_settings
from test_ctl import run_ctl

_MIB = 1024 * 1024


class _FileServer(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = self.server.payload
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Content-Type", "application/octet-stream")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, fmt, *args):
        return


def _metric(text: str, name: str) -> int:
    prefix = name + " "
    for line in text.splitlines():
        if line.startswith(prefix):
            return int(line[len(prefix) :])
    raise AssertionError(f"{name} missing from metrics")


def _ctl(proxy, *args):
    return run_ctl("-L", proxy.mgmt[0], "-P", proxy.mgmt[1], *args, credentials=proxy.admin)


def _fetch(curl: str, proxy, flag: str, url: str, destination: Path) -> None:
    user, password = proxy.user
    result = subprocess.run(
        [
            curl, "--silent", "--show-error", "--fail", "--max-time", "30",
            "--proxy-user", f"{user}:{password}",
            flag, f"{proxy.socks[0]}:{proxy.socks[1]}",
            "--output", str(destination), url,
        ],
        capture_output=True, text=True, timeout=40, check=False,
    )
    assert result.returncode == 0, result.stderr
    assert password not in result.stderr


def _wrong_password(curl: str, proxy, port: int) -> None:
    result = subprocess.run(
        [
            curl, "--silent", "--show-error", "--max-time", "20",
            "--proxy-user", "user:s3cret-value",
            "--socks5-hostname", f"{proxy.socks[0]}:{proxy.socks[1]}",
            f"http://127.0.0.1:{port}/blob",
        ],
        capture_output=True, text=True, timeout=30, check=False,
    )
    assert result.returncode != 0
    log = _ctl(proxy, "LOG")
    assert log.returncode == 0, log.stderr
    failed = [line for line in log.stdout.splitlines() if "auth-fail" in line]
    assert failed
    assert any(" user " in f" {line} " for line in failed)
    assert "s3cret-value" not in log.stdout + log.stderr


# FR-005, FR-006, FR-042, FR-053
def test_curl_transfer_and_management_commands(fresh_proxy, tmp_path):
    curl = shutil.which("curl")
    if curl is None:
        pytest.fail("curl is required for the end-to-end client tests")
    apply_settings(fresh_proxy.mgmt, fresh_proxy.admin, {"allow-loopback": "on"})
    payload = os.urandom(_MIB)
    expected = hashlib.sha256(payload).hexdigest()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _FileServer)
    server.payload = payload
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        port = server.server_address[1]
        hostname = tmp_path / "hostname.bin"
        literal = tmp_path / "literal.bin"
        _fetch(curl, fresh_proxy, "--socks5-hostname", f"http://localhost:{port}/blob", hostname)
        _fetch(curl, fresh_proxy, "--socks5", f"http://127.0.0.1:{port}/blob", literal)
        assert hashlib.sha256(hostname.read_bytes()).hexdigest() == expected
        assert hashlib.sha256(literal.read_bytes()).hexdigest() == expected

        metrics = _ctl(fresh_proxy, "METRICS")
        assert metrics.returncode == 0, metrics.stderr
        assert _metric(metrics.stdout, "sessions_total") >= 2
        assert _metric(metrics.stdout, "bytes_destination_to_client") >= 2 * _MIB

        _wrong_password(curl, fresh_proxy, port)

        added = _ctl(fresh_proxy, "USER", "ADD", "carol", "user", "hidden-pass")
        assert added.returncode == 0, added.stderr
        assert "hidden-pass" not in added.stdout + added.stderr
        users = _ctl(fresh_proxy, "USERS")
        assert users.returncode == 0, users.stderr
        assert "carol user " in users.stdout
        assert "hidden-pass" not in users.stdout
        deleted = _ctl(fresh_proxy, "USER", "DEL", "carol")
        assert deleted.returncode == 0, deleted.stderr
        assert deleted.stdout.startswith("closed ")

        changed = _ctl(fresh_proxy, "SET", "connect-timeout", "3")
        assert changed.returncode == 0, changed.stderr
        current = _ctl(fresh_proxy, "GET", "connect-timeout")
        assert current.returncode == 0, current.stderr
        assert current.stdout == "3\n"

        unknown = _ctl(fresh_proxy, "NOTACOMMAND")
        assert unknown.returncode == 1
        assert unknown.stdout == "" and unknown.stderr != ""
    finally:
        server.shutdown()
        thread.join(timeout=5)
        server.server_close()
