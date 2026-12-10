#!/bin/sh
# BR-006, FR-053, FR-054. Capture the report demos using built binaries.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
cd "$root"
exec python3 - <<'PYTHON'
from contextlib import ExitStack
import os
from pathlib import Path
import selectors
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

HOST = "127.0.0.1"
SOCKS, MGMT, HTTP, REFUSED = 1080, 8080, 8000, 8001
SERVER = "bin/socks5d"
CTL = "bin/socks5ctl"
REPORT = Path("docs/report")
ENV = dict(os.environ, LC_ALL="C", S5MP_USER="demo-admin", S5MP_PASS="demo-admin-pass")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def handle_signal(signum, _frame):
    raise SystemExit(128 + signum)


def reserve(stack, port):
    listener = stack.enter_context(socket.socket())
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        listener.bind((HOST, port))
    except OSError as error:
        raise RuntimeError(f"{HOST}:{port} is unavailable: {error}") from error
    return listener


def start(stack, command, log):
    sink = stack.enter_context(log.open("wb"))
    process = subprocess.Popen(command, env=ENV, stdout=sink, stderr=subprocess.STDOUT)
    stack.callback(stop, process)
    return process


def ready(process, port, log):
    deadline = time.monotonic() + 5
    while process.poll() is None and time.monotonic() < deadline:
        try:
            with socket.create_connection((HOST, port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError(f"service did not listen on {HOST}:{port}: {log.read_text().strip()}")


def command_line(command):
    lines = ["$"]
    for arg in command:
        word = shlex.quote(arg)
        if len(lines[-1]) + len(word) > 72:
            lines.append(" ")
        lines[-1] += " " + word
    return (" " + chr(92) + "\n").join(lines) + "\n"


def capture(command, expected=0, output_contains=""):
    result = subprocess.run(
        command, env=ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, timeout=15, check=False,
    )
    if result.returncode != expected:
        raise RuntimeError(
            f"{shlex.join(command)} exited {result.returncode}, expected {expected}\n"
            f"{result.stdout.rstrip()}"
        )
    if output_contains not in result.stdout:
        raise RuntimeError(f"unexpected output from {shlex.join(command)}: {result.stdout.rstrip()}")
    transcript = command_line(command) + result.stdout
    if expected:
        transcript += f"(exit status {expected})\n"
    return transcript


def capture_watch():
    command = [CTL, "-w", "1"]
    with tempfile.TemporaryFile() as errors:
        process = subprocess.Popen(command, env=ENV, stdout=subprocess.PIPE, stderr=errors)
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(process.stdout, selectors.EVENT_READ)
                data = b""
                deadline = time.monotonic() + 10
                while data.count(b"\n\n") < 3:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        raise RuntimeError("socks5ctl watch timed out before three metrics blocks")
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        errors.seek(0)
                        raise RuntimeError(f"socks5ctl watch ended early: {errors.read().decode()}")
                    data += chunk
            process.send_signal(signal.SIGINT)
            tail, _ = process.communicate(timeout=3)
            errors.seek(0)
            error_output = errors.read()
            if process.returncode != 0 or error_output or (data + tail).count(b"\n\n") != 3:
                raise RuntimeError(f"socks5ctl watch did not stop cleanly: {error_output.decode()}")
            return f"$ {shlex.join(command)}\n{(data + tail).decode()}(stopped with SIGINT)\n"
        finally:
            stop(process)
            process.stdout.close()


def curl(port, password):
    return [
        "curl", "--disable", "--silent", "--show-error", "--fail", "--max-time", "10",
        "--noproxy", "", "--socks5-hostname", f"{HOST}:{SOCKS}",
        "--proxy-user", f"demo-user:{password}", f"http://localhost:{port}/",
    ]


def main():
    for program in (SERVER, CTL):
        if not os.access(program, os.X_OK):
            raise RuntimeError(f"missing {program}; run make first")
    if shutil.which("curl") is None:
        raise RuntimeError("curl is required")
    with ExitStack() as stack:
        work = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix=".capture-", dir=REPORT)))
        site = work / "site"
        site.mkdir()
        (site / "index.html").write_text("Hello from the SOCKS5 demo.\n", encoding="utf-8")

        # Reserve the refused destination for the whole demo, without listening.
        reserve(stack, REFUSED)
        with ExitStack() as probes:
            for port in (SOCKS, MGMT, HTTP):
                reserve(probes, port)

        http_log = work / "http.log"
        http = start(stack, [
            sys.executable, "-m", "http.server", str(HTTP), "--bind", HOST,
            "--directory", str(site),
        ], http_log)
        ready(http, HTTP, http_log)

        proxy_log = work / "proxy.log"
        proxy = start(stack, [
            SERVER, "-l", HOST, "-L", HOST, "-u", "demo-user:demo-user-pass",
            "-a", "demo-admin:demo-admin-pass",
        ], proxy_log)
        ready(proxy, MGMT, proxy_log)
        capture([CTL, "SET", "allow-loopback", "on"])

        demo = {
            "curl-socks5h": capture(curl(HTTP, "demo-user-pass"), output_contains="Hello from the SOCKS5 demo."),
            "curl-bad-password": capture(
                curl(HTTP, "wrong-password"), expected=97, output_contains="rejected by the SOCKS5 server",
            ),
            "curl-refused": capture(curl(REFUSED, "demo-user-pass"), expected=97, output_contains="(5)"),
            "socks5ctl-metrics": capture([CTL, "METRICS"]),
            "socks5ctl-users": capture([CTL, "USERS"]),
            "socks5ctl-user-add-del": (
                capture([CTL, "USER", "ADD", "visitor", "user", "demo-visitor-pass"])
                + capture([CTL, "USER", "DEL", "visitor"])
            ),
            "socks5ctl-get-set": (
                capture([CTL, "GET", "max-clients"])
                + capture([CTL, "SET", "max-clients", "256"])
            ),
            "socks5ctl-log": capture([CTL, "LOG", "3"]),
            "socks5ctl-watch": capture_watch(),
        }
        dest = REPORT / "examples"
        for name, transcript in demo.items():
            (work / f"{name}.txt").write_text(transcript, encoding="utf-8")
        dest.mkdir(exist_ok=True)
        for name in demo:
            (work / f"{name}.txt").replace(dest / f"{name}.txt")
        print(f"Captured {len(demo)} transcripts in {dest}")


for sig in (signal.SIGINT, signal.SIGTERM):
    signal.signal(sig, handle_signal)
try:
    main()
except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
    raise SystemExit(f"capture-examples: {error}") from error
PYTHON
