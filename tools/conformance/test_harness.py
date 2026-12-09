"""Self-tests for the conformance harness without a proxy."""

import errno
import random
import socket
from contextlib import contextmanager

import pytest

from harness.chunking import Close, Mode, recv_exact, send_chunked, wait_close
from harness.mocks import refused_port
from harness.socks5 import (
    Reply,
    auth,
    connect_ipv4,
    connect_ipv6,
    connect_name,
    greeting,
    read_reply,
    request,
)


@contextmanager
def socket_pair():
    first, second = socket.socketpair()
    with first, second:
        yield first, second


# NFR-003, FR-011
@pytest.mark.parametrize("mode", list(Mode))
def test_chunking_round_trip(echo, rng, mode):
    with socket.create_connection(echo.address, timeout=2) as peer:
        for _ in range(200):
            data = rng.randbytes(rng.randint(1, 16))
            send_chunked(peer, data, mode, random.Random(rng.getrandbits(32)))
            assert recv_exact(peer, len(data), 2) == data
        peer.shutdown(socket.SHUT_WR)
        assert wait_close(peer, 2) is Close.FIN


# NFR-003
def test_random_splits_repeat_and_pipeline_writes_once():
    class RecordingSocket:
        def __init__(self):
            self.writes = []

        def sendall(self, data):
            self.writes.append(bytes(data))

        def send(self, data):
            self.writes.append(bytes(data))
            return len(data)

    data = bytes(range(255))
    first, second, pipeline = RecordingSocket(), RecordingSocket(), RecordingSocket()
    send_chunked(first, data, Mode.RANDOM, random.Random(42))
    send_chunked(second, data, Mode.RANDOM, random.Random(42))
    send_chunked(pipeline, data, Mode.PIPELINED, random.Random(42))
    assert first.writes == second.writes
    assert len(first.writes) > 1
    assert b"".join(first.writes) == data
    assert pipeline.writes == [data]


# NFR-003, FR-011
def test_pipelined_short_write_fails_without_retrying():
    class ShortWriter:
        def send(self, data):
            assert data == b"abc"
            return 1

    with pytest.raises(OSError, match="sent 1 of 3 bytes"):
        send_chunked(ShortWriter(), b"abc", Mode.PIPELINED, random.Random(42))


# FR-015
def test_sink_and_close_detection(sink, reset):
    with socket.create_connection(sink.address, timeout=2) as peer:
        peer.sendall(b"saved\x00bytes")
        assert wait_close(peer, 0.01) is Close.OPEN
        assert peer.gettimeout() == 2
        peer.shutdown(socket.SHUT_WR)
        assert wait_close(peer, 2) is Close.FIN
    assert sink.received() == b"saved\x00bytes"
    with socket.create_connection(reset.address, timeout=2) as peer:
        assert wait_close(peer, 2) is Close.RST


# FR-015
def test_close_detection_can_leave_unread_data():
    with socket_pair() as (sender, reader):
        sender.sendall(b"still buffered")
        sender.shutdown(socket.SHUT_WR)
        assert wait_close(reader, 0.5, drain=False) is Close.OPEN
        assert recv_exact(reader, 14, 0.5) == b"still buffered"
        assert wait_close(reader, 0.5, drain=False) is Close.FIN


# NFR-003
def test_source_repeats_known_bytes(source):
    with socket.create_connection(source.address, timeout=2) as peer:
        assert recv_exact(peer, 15, 2) == b"abcabcabcabcabc"


# NFR-003
def test_silent_peer_applies_backpressure(silent):
    with socket.create_connection(silent.address, timeout=2) as peer:
        peer.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
        peer.settimeout(0.1)
        with pytest.raises(socket.timeout):
            peer.sendall(b"x" * (2 * 1024 * 1024))
        assert wait_close(peer, 0.01) is Close.OPEN


# NFR-003
def test_echo_accepts_ipv6_and_parallel_peers(echo_v6):
    with socket.create_connection(echo_v6.address, timeout=2) as first:
        with socket.create_connection(echo_v6.address, timeout=2) as second:
            second.sendall(b"second")
            first.sendall(b"first")
            assert recv_exact(first, 5, 2) == b"first"
            assert recv_exact(second, 6, 2) == b"second"


# FR-015
@pytest.mark.parametrize("family", [socket.AF_INET, socket.AF_INET6])
def test_refused_port_is_not_listening(family):
    with socket.socket(family, socket.SOCK_STREAM) as peer:
        peer.settimeout(2)
        with pytest.raises(ConnectionRefusedError) as error:
            peer.connect(refused_port(family))
        assert error.value.errno == errno.ECONNREFUSED


# FR-011, FR-015
def test_wire_builders():
    assert greeting(b"\0\2") == b"\5\2\0\2"
    assert auth(b"alice", b"pass", ver=2) == b"\2\5alice\4pass"
    assert connect_ipv4("192.0.2.1", 443) == b"\5\1\0\1\xc0\0\2\1\x01\xbb"
    assert connect_ipv6("::1", 80) == b"\5\1\0\4" + b"\0" * 15 + b"\1\0P"
    assert connect_name(b"a\0b", 80) == b"\5\1\0\3\3a\0b\0P"
    assert request(9, 255, b"raw", 0, rsv=1) == b"\5\t\1\xffraw\0\0"


# FR-015
@pytest.mark.parametrize(
    ("wire", "reply"),
    [
        (b"\5\0\0\1\x7f\0\0\1\x12\x34", Reply(5, 0, 0, 1, b"\x7f\0\0\1", 4660)),
        (b"\5\2\0\3\3abc\0P", Reply(5, 2, 0, 3, b"abc", 80)),
        (b"\5\0\0\4" + b"\0" * 16 + b"\0P", Reply(5, 0, 0, 4, b"\0" * 16, 80)),
    ],
)
def test_reply_reader_preserves_trailing_bytes(wire, reply):
    with socket_pair() as (sender, reader):
        sender.sendall(wire + b"tail")
        reader.settimeout(3)
        assert read_reply(reader, 0.5) == reply
        assert reader.gettimeout() == 3
        assert recv_exact(reader, 4, 0.5) == b"tail"


# FR-015
def test_short_unknown_and_timed_out_replies():
    with socket_pair() as (sender, reader):
        sender.sendall(b"\5\0\0\1\x7f")
        sender.shutdown(socket.SHUT_WR)
        with pytest.raises(EOFError, match="expected"):
            read_reply(reader, 0.5)
    with socket_pair() as (sender, reader):
        sender.sendall(b"\5\0\0\xff")
        with pytest.raises(ValueError, match="ATYP"):
            read_reply(reader, 0.5)
    with socket_pair() as (sender, reader):
        sender.sendall(b"\5\0\0\4")
        with pytest.raises(socket.timeout):
            read_reply(reader, 0.01)
        assert reader.gettimeout() is None
