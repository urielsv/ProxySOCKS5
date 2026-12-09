"""Loopback mock destinations for the SOCKS5 conformance suite."""

import errno
import socket
import socketserver
import struct
import threading


def _loopback(family: int) -> str:
    if family == socket.AF_INET:
        return "127.0.0.1"
    if family == socket.AF_INET6:
        return "::1"
    raise ValueError(f"Unsupported address family: {family}")


class _Handler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        self.server.mock.serve_connection(self.request)


class _Server(socketserver.ThreadingTCPServer):
    def __init__(self, mock: "_Mock", family: int):
        self.mock = mock
        self.address_family = family
        super().__init__((_loopback(family), 0), _Handler)

    def shutdown_request(self, request: socket.socket) -> None:
        # Closing directly preserves the abortive linger configured by Reset.
        self.close_request(request)


class _Mock:
    def __init__(self, family: int = socket.AF_INET):
        self._stopping = threading.Event()
        self._connections: set[socket.socket] = set()
        self._lock = threading.Lock()
        self._errors: list[Exception] = []
        self._server = _Server(self, family)
        try:
            self._configure_listener(self._server.socket)
            self.address = self._server.server_address[:2]
            self._thread = threading.Thread(
                target=self._server.serve_forever, kwargs={"poll_interval": 0.02}, daemon=True
            )
            self._thread.start()
        except BaseException:
            self._server.server_close()
            raise

    def _configure_listener(self, listener: socket.socket) -> None:
        pass

    def serve_connection(self, peer: socket.socket) -> None:
        with self._lock:
            if self._stopping.is_set():
                return
            self._connections.add(peer)
        try:
            self._handle(peer)
        except ConnectionError:
            # A client can end a test while a mock is still reading or writing.
            pass
        except Exception as error:
            with self._lock:
                self._errors.append(error)
        finally:
            with self._lock:
                self._connections.remove(peer)

    def close(self) -> None:
        if self._stopping.is_set():
            return
        self._stopping.set()
        self._server.shutdown()
        self._thread.join()
        with self._lock:
            for peer in self._connections:
                try:
                    peer.shutdown(socket.SHUT_RDWR)
                except OSError as error:
                    if error.errno not in (errno.ENOTCONN, errno.ECONNRESET, errno.EPIPE):
                        self._errors.append(error)
        self._server.server_close()
        if self._errors:
            raise RuntimeError("Mock destination failed") from self._errors[0]


class Echo(_Mock):
    def _handle(self, peer: socket.socket) -> None:
        while data := peer.recv(4096):
            peer.sendall(data)


class Sink(_Mock):
    def __init__(self, family: int = socket.AF_INET):
        self._received = bytearray()
        super().__init__(family)

    def _handle(self, peer: socket.socket) -> None:
        while data := peer.recv(4096):
            with self._lock:
                self._received.extend(data)

    def received(self) -> bytes:
        with self._lock:
            return bytes(self._received)


class Source(_Mock):
    def __init__(self, pattern: bytes, family: int = socket.AF_INET):
        if not pattern:
            raise ValueError("Source pattern must be nonempty")
        self._chunk = pattern * max(1, 4096 // len(pattern))
        super().__init__(family)

    def _handle(self, peer: socket.socket) -> None:
        while not self._stopping.is_set():
            peer.sendall(self._chunk)


class Silent(_Mock):
    def _configure_listener(self, listener: socket.socket) -> None:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)

    def _handle(self, peer: socket.socket) -> None:
        self._stopping.wait()


class Reset(_Mock):
    def _handle(self, peer: socket.socket) -> None:
        peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))


def refused_port(family: int) -> tuple[str, int]:
    with socket.socket(family, socket.SOCK_STREAM) as unlistened:
        unlistened.bind((_loopback(family), 0))
        host, port, *_ = unlistened.getsockname()
    return host, port
