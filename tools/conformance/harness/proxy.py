"""A socks5d process for one conformance test or session."""

import os
import resource
import shlex
import signal
import socket
import subprocess
import tempfile
import time
from pathlib import Path

SIGTERM_GRACE_S = 10

# strerror(EADDRINUSE) is "Address already in use"; the spec also names the errno.
_IN_USE = ("EADDRINUSE", "Address already in use")
_SANITIZER_MARKERS = (
    "ERROR: AddressSanitizer",
    "ERROR: LeakSanitizer",
    "ERROR: ThreadSanitizer",
    "WARNING: ThreadSanitizer",
    "runtime error:",
)


def time_scale() -> float:
    """CONFORMANCE_TIME_SCALE stretches readiness. It is 10 under valgrind."""
    raw = os.environ.get("CONFORMANCE_TIME_SCALE", "1")
    try:
        scale = float(raw)
    except ValueError as error:
        raise RuntimeError("CONFORMANCE_TIME_SCALE must be a number") from error
    if scale <= 0:
        raise RuntimeError("CONFORMANCE_TIME_SCALE must be positive")
    return scale


def _tail(text: str, limit: int = 50) -> str:
    return "\n".join(text.splitlines()[-limit:])


def _address_in_use(stderr: str) -> bool:
    return any(marker in stderr for marker in _IN_USE)


def _sanitizer_report(stderr: str) -> str | None:
    for marker in _SANITIZER_MARKERS:
        if marker in stderr:
            return marker
    # Valgrind prefixes the line with "==<pid>==". A zero count is a clean run.
    for line in stderr.splitlines():
        index = line.find("ERROR SUMMARY:")
        if index < 0:
            continue
        count = line[index + len("ERROR SUMMARY:") :].lstrip()
        if not count.startswith("0"):
            return line.strip()
    return None


def _loopback_ports() -> tuple[tuple[str, int], tuple[str, int]]:
    socks = socket.socket()
    mgmt = socket.socket()
    try:
        socks.bind(("127.0.0.1", 0))
        mgmt.bind(("127.0.0.1", 0))
        return ("127.0.0.1", socks.getsockname()[1]), ("127.0.0.1", mgmt.getsockname()[1])
    finally:
        socks.close()
        mgmt.close()


def _nofile(limit: int | None):
    if limit is None:
        return None

    def restrict() -> None:
        resource.setrlimit(resource.RLIMIT_NOFILE, (limit, limit))

    return restrict


def _signal_group(proc: subprocess.Popen, sig: int) -> None:
    try:
        os.killpg(proc.pid, sig)
    except ProcessLookupError:
        pass


class ProxyProcess:
    """socks5d on loopback, in its own process group, with a seeded user and admin."""

    def __init__(self) -> None:
        self.user = ("user", "ordinary")
        self.admin = ("admin", "password")
        self.socks = ("127.0.0.1", 0)
        self.mgmt = ("127.0.0.1", 0)
        self.nofile: int | None = None
        self.block_stdout = False
        self._proc: subprocess.Popen | None = None
        self._stderr_path: str | None = None
        self._stdout_path: str | None = None
        self._stdout_hold: int | None = None

    @property
    def pid(self) -> int:
        if self._proc is None:
            raise RuntimeError("proxy is not running")
        return self._proc.pid

    def access_log(self) -> str:
        if self._stdout_path is None:
            return ""
        return Path(self._stdout_path).read_text(errors="replace")

    def stderr(self) -> str:
        return self._read_stderr()

    def poll(self) -> int | None:
        if self._proc is None:
            return None
        return self._proc.poll()

    def start(self, timeout: float) -> None:
        """Wait until both ports accept. One new pair of ports when the first bind is in use."""
        if self._proc is not None:
            raise RuntimeError("proxy is already running")
        for attempt in range(2):
            self._launch()
            ready = False
            try:
                ready = self._await_ready(timeout)
            finally:
                if not ready:
                    self._reap()
            if ready:
                return
            try:
                stderr = self._read_stderr()
            finally:
                self._discard_stderr()
                self._discard_stdout()
            if attempt == 0 and _address_in_use(stderr):
                continue
            raise RuntimeError("proxy did not become ready\n" + _tail(stderr))

    def stop(self) -> None:
        """SIGTERM the process group. Fail unless it exits 0 within 10 s with a clean stderr."""
        proc = self._proc
        if proc is None:
            self._discard_stderr()
            self._discard_stdout()
            return
        self._proc = None
        stderr = ""
        try:
            if proc.poll() is None:
                _signal_group(proc, signal.SIGTERM)
                try:
                    proc.wait(SIGTERM_GRACE_S)
                except subprocess.TimeoutExpired:
                    _signal_group(proc, signal.SIGKILL)
                    proc.wait(5)
                    stderr = self._read_stderr()
                    raise RuntimeError("proxy ignored SIGTERM for 10s\n" + _tail(stderr))
            stderr = self._read_stderr()
        finally:
            self._discard_stderr()
            self._discard_stdout()
        problems = []
        if proc.returncode != 0:
            problems.append(f"exit status {proc.returncode}")
        report = _sanitizer_report(stderr)
        if report is not None:
            problems.append(report)
        if problems:
            detail = "; ".join(problems)
            raise RuntimeError(f"proxy teardown failed: {detail}\n{_tail(stderr)}")

    def _launch(self) -> None:
        root = Path(__file__).resolve().parents[3]
        binary = os.environ.get("SOCKS5D") or str(root / "bin" / "socks5d")
        self.socks, self.mgmt = _loopback_ports()
        command = [
            *shlex.split(os.environ.get("SOCKS5D_WRAPPER", "")),
            binary,
            "-l", "127.0.0.1", "-p", str(self.socks[1]),
            "-L", "127.0.0.1", "-P", str(self.mgmt[1]),
            "-u", f"{self.user[0]}:{self.user[1]}",
            "-a", f"{self.admin[0]}:{self.admin[1]}",
        ]
        fd, path = tempfile.mkstemp(prefix="socks5d-stderr-")
        self._stderr_path = path
        stdout_fd = self._open_stdout()
        try:
            self._proc = subprocess.Popen(
                command,
                stdin=subprocess.DEVNULL,
                stdout=stdout_fd,
                stderr=fd,
                start_new_session=True,
                preexec_fn=_nofile(self.nofile),
            )
        except FileNotFoundError as error:
            missing = error.filename or binary
            raise RuntimeError(f"conformance tool not found: {missing}") from error
        finally:
            os.close(fd)
            os.close(stdout_fd)
            if self._proc is None:
                self._discard_stderr()
                self._discard_stdout()

    def _await_ready(self, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        pending = [self.socks, self.mgmt]
        while pending:
            if self._proc is None or self._proc.poll() is not None:
                return False
            if time.monotonic() >= deadline:
                return False
            still = []
            for addr in pending:
                try:
                    with socket.create_connection(addr, 0.2):
                        pass
                except OSError:
                    still.append(addr)
            pending = still
            if pending:
                time.sleep(0.01)
        return True

    def _reap(self) -> None:
        proc = self._proc
        self._proc = None
        if proc is None or proc.poll() is not None:
            return
        _signal_group(proc, signal.SIGTERM)
        try:
            proc.wait(1)
        except subprocess.TimeoutExpired:
            _signal_group(proc, signal.SIGKILL)
            proc.wait(5)

    def _open_stdout(self) -> int:
        if not self.block_stdout:
            fd, path = tempfile.mkstemp(prefix="socks5d-stdout-")
            self._stdout_path = path
            return fd
        read_end, write_end = os.pipe()
        os.set_blocking(write_end, False)
        blob = b"x" * 65536
        while True:
            try:
                os.write(write_end, blob)
            except BlockingIOError:
                break
        os.set_blocking(write_end, True)
        self._stdout_hold = read_end
        return write_end

    def _discard_stdout(self) -> None:
        if self._stdout_hold is not None:
            os.close(self._stdout_hold)
            self._stdout_hold = None
        if self._stdout_path is not None:
            Path(self._stdout_path).unlink(missing_ok=True)
            self._stdout_path = None

    def _read_stderr(self) -> str:
        if self._stderr_path is None:
            return ""
        return Path(self._stderr_path).read_text(errors="replace")

    def _discard_stderr(self) -> None:
        if self._stderr_path is None:
            return
        Path(self._stderr_path).unlink(missing_ok=True)
        self._stderr_path = None
