"""FR-001, FR-002, FR-003, FR-004, FR-012: curl through IPv4 and IPv6 SOCKS listeners.

Pass an additional local non-loopback IPv6 address to exercise IPv6 destinations.
"""
import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import socket
import subprocess
from tempfile import TemporaryFile
from threading import Thread
from time import monotonic, sleep


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b"socks5-connect-ok")

    def log_message(self, *_):
        pass


def wait_for_listener(process, host, port):
    deadline = monotonic() + 5
    while process.poll() is None and monotonic() < deadline:
        try:
            with socket.create_connection((host, port), timeout=0.25):
                return
        except OSError:
            sleep(0.02)
    raise RuntimeError(f"SOCKS listener did not start on {host}:{port}")


def smoke(binary, target):
    family = socket.AF_INET6 if ":" in target else socket.AF_INET

    class TargetServer(HTTPServer):
        address_family = family

    with TargetServer((target, 0), Handler) as server, TemporaryFile() as stderr:
        worker = Thread(target=server.serve_forever)
        worker.start()
        try:
            for listener in ("127.0.0.1", "::1"):
                listener_family = socket.AF_INET6 if ":" in listener else socket.AF_INET
                with socket.socket(listener_family) as reserve:
                    reserve.bind((listener, 0))
                    port = reserve.getsockname()[1]
                with subprocess.Popen(
                    [binary, "-l", listener, "-p", str(port), "-u", "smoke:password"],
                    stdout=subprocess.DEVNULL,
                    stderr=stderr,
                ) as process:
                    try:
                        wait_for_listener(process, listener, port)
                        host = f"[{target}]" if family == socket.AF_INET6 else target
                        proxy = f"[{listener}]" if listener_family == socket.AF_INET6 else listener
                        result = subprocess.check_output(
                            ["curl", "--silent", "--show-error", "--fail", "--max-time", "5",
                             "--noproxy", "", "--socks5", f"{proxy}:{port}", "--proxy-user",
                             "smoke:password", f"http://{host}:{server.server_port}/"],
                        )
                        if result != b"socks5-connect-ok":
                            raise RuntimeError(f"Unexpected response through {listener}: {result!r}")
                    finally:
                        if process.poll() is None:
                            process.terminate()
                            try:
                                process.wait(timeout=5)
                            except subprocess.TimeoutExpired:
                                process.kill()
                                process.wait()
                                raise
                    if process.returncode != 0:
                        raise RuntimeError(f"socks5d exited {process.returncode}")
                    print(f"CONNECT through {listener} to {target}: OK")
        except (OSError, RuntimeError, subprocess.SubprocessError):
            stderr.seek(0)
            print(stderr.read().decode(errors="replace"))
            raise
        finally:
            server.shutdown()
            worker.join()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", nargs="+", help="local non-loopback destination addresses")
    parser.add_argument("--binary", default="bin/socks5d", type=Path)
    args = parser.parse_args()
    for target in args.target:
        smoke(str(args.binary.resolve()), target)


if __name__ == "__main__":
    main()
