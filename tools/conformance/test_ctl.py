"""One-shot management client against the executable and the real proxy."""

import os
from pathlib import Path
import select
import signal
import socket
import subprocess
import time

import pytest

from test_mgmt_protocol import launch_proxy


def run_ctl(*args, credentials=None):
    environment = os.environ.copy()
    environment.pop("S5MP_USER", None)
    environment.pop("S5MP_PASS", None)
    if credentials is not None:
        environment.update(S5MP_USER=credentials[0], S5MP_PASS=credentials[1])
    default = Path(__file__).resolve().parents[2] / "bin" / "socks5ctl"
    return subprocess.run(
        [os.environ.get("SOCKS5CTL", str(default)), *map(str, args)],
        env=environment, capture_output=True, text=True, timeout=15, check=False,
    )


# NFR-019, NFR-020, NFR-013, NFR-011
@pytest.mark.parametrize("args,code,output", [
    (["-h"], 0, "Usage: socks5ctl"),
    (["-v"], 0, "socks5ctl 1.0.0"),
    ([], 2, ""),
    (["-u", "admin:private", "-L", "localhost", "USERS"], 2, ""),
    (["-u", "admin:private", "-P", "0", "USERS"], 2, ""),
    (["-u", "admin:private", "USERS\r\nQUIT"], 2, ""),
    (["-w", "0"], 2, ""),
    (["-w", "2", "USERS"], 2, ""),
])
def test_local_options(args, code, output):
    result = run_ctl(*args)
    assert result.returncode == code
    assert output in result.stdout
    assert bool(result.stderr) == (code != 0)
    assert "private" not in result.stdout + result.stderr


# FR-053, FR-055, NFR-019, NFR-020
@pytest.mark.parametrize("host", ["127.0.0.1", "::1"])
def test_one_shot_commands(host):
    with launch_proxy(host) as (_, _, address):
        options = ["-L", address[0], "-P", address[1]]
        users = run_ctl(*options, "USERS", credentials=("admin", "password"))
        assert users.returncode == 0, users.stderr
        assert users.stdout == "admin admin 0\nuser user 0\n"
        assert users.stderr == ""
        metrics = run_ctl(*options, "-u", "admin:password", "METRICS",
                          credentials=("wrong", "wrong"))
        assert metrics.returncode == 0, metrics.stderr
        assert "mgmt_sessions_current 1\n" in metrics.stdout
        assert "+OK" not in metrics.stdout and "\n.\n" not in metrics.stdout
        value = run_ctl(*options, "GET", "max-clients", credentials=("admin", "password"))
        assert value.returncode == 0, value.stderr
        assert value.stdout == "1000\n"
        quit_reply = run_ctl(*options, "QUIT", credentials=("admin", "password"))
        assert quit_reply.returncode == 0, quit_reply.stderr
        assert quit_reply.stdout == "bye\n"


# FR-053, NFR-011: operands beginning with '-' and password spaces are preserved.
def test_password_operands_and_server_errors():
    with launch_proxy() as (_, _, address):
        options = ["-L", address[0], "-P", address[1], "-u", "admin:password"]
        added = run_ctl(*options, "USER", "ADD", ".alice", "admin", "-pass word:tail")
        assert added.returncode == 0, added.stderr
        assert added.stdout == "\n"
        users = run_ctl("-L", address[0], "-P", address[1], "USERS",
                        credentials=(".alice", "-pass word:tail"))
        assert users.returncode == 0, users.stderr
        assert users.stdout.startswith(".alice admin 0\n")
        unknown = run_ctl(*options, "GET", "missing")
        assert unknown.returncode == 1
        assert unknown.stdout == "" and unknown.stderr == "UNKNOWN\n"
        denied = run_ctl("-L", address[0], "-P", address[1], "-u", "admin:private", "USERS")
        assert denied.returncode == 1
        assert denied.stdout == "" and denied.stderr == "AUTH\n"
        assert "private" not in denied.stdout + denied.stderr


# FR-055: connection errors have a distinct exit code.
def test_refused_connection():
    with socket.socket() as reserved:
        reserved.bind(("127.0.0.1", 0))
        result = run_ctl("-P", reserved.getsockname()[1], "-u", "admin:private", "USERS")
    assert result.returncode == 3
    assert result.stdout == "" and result.stderr
    assert "private" not in result.stderr


# FR-054: one login, a metrics body each second, SIGINT then QUIT and exit 0.
def test_watch_prints_three_blocks_then_quits():
    with launch_proxy() as (_, _, address):
        default = Path(__file__).resolve().parents[2] / "bin" / "socks5ctl"
        process = subprocess.Popen(
            [os.environ.get("SOCKS5CTL", str(default)), "-L", address[0], "-P", str(address[1]),
             "-u", "admin:password", "-w", "1"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        chunks = []
        try:
            deadline = time.monotonic() + 8
            while time.monotonic() < deadline and b"".join(chunks).count(b"\n\n") < 3:
                ready, _, _ = select.select([process.stdout], [], [], 0.2)
                if not ready:
                    assert process.poll() is None, process.stderr.read()
                    continue
                piece = os.read(process.stdout.fileno(), 4096)
                if piece == b"":
                    break
                chunks.append(piece)
            assert b"".join(chunks).count(b"\n\n") >= 3
            process.send_signal(signal.SIGINT)
            output, errors = process.communicate(timeout=5)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
        text = b"".join(chunks) + output
        assert process.returncode == 0, errors
        assert errors == b""
        assert b"password" not in text
        blocks = [part for part in text.split(b"\n\n") if part]
        assert len(blocks) == 3
        assert all(b"sessions_total " in part for part in blocks)


# NFR-003: downstream readers can consume each body line before the reply ends.
def test_body_line_is_visible_before_terminator():
    import select

    default = Path(__file__).resolve().parents[2] / "bin" / "socks5ctl"
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        process = subprocess.Popen(
            [os.environ.get("SOCKS5CTL", str(default)), "-P", str(listener.getsockname()[1]),
             "-u", "admin:password", "USERS"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        try:
            with listener.accept()[0] as peer, peer.makefile("rb") as stream:
                peer.settimeout(5)
                peer.sendall(b"+OK S5MP/1 test ready\r\n")
                assert stream.readline() == b"LOGIN admin password\r\n"
                peer.sendall(b"+OK\r\n")
                assert stream.readline() == b"USERS\r\n"
                peer.sendall(b"+OK\r\n..first-body-line\r\n")
                ready, _, _ = select.select([process.stdout], [], [], 2)
                assert ready, "Client buffered a complete body line while waiting for the terminator"
                assert process.stdout.readline() == b".first-body-line\n"
                peer.sendall(b".\r\n")
                assert stream.readline() == b"QUIT\r\n"
                peer.sendall(b"+OK bye\r\n")
            output, errors = process.communicate(timeout=5)
            assert process.returncode == 0
            assert output == b"" and errors == b""
        finally:
            if process.poll() is None:
                process.kill()
            process.wait(timeout=5)
            process.stdout.close()
            process.stderr.close()
