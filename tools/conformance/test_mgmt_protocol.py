"""Wire conformance for the S5MP management protocol."""

from contextlib import ExitStack, contextmanager
import os
from pathlib import Path
import shlex
import signal
import socket
import subprocess
from time import monotonic, sleep

import pytest

from harness.chunking import Mode, recv_exact, send_chunked
from harness.socks5 import auth, connect_ipv4, greeting, read_reply


@contextmanager
def launch_proxy(host="127.0.0.1"):
    family = socket.AF_INET6 if ":" in host else socket.AF_INET
    with socket.socket() as socks, socket.socket(family) as management:
        socks.bind(("127.0.0.1", 0))
        management.bind((host, 0))
        socks_port = socks.getsockname()[1]
        mgmt_address = (host, management.getsockname()[1])

    default_binary = Path(__file__).resolve().parents[2] / "bin" / "socks5d"
    command = [
        *shlex.split(os.environ.get("SOCKS5D_WRAPPER", "")),
        os.environ.get("SOCKS5D", str(default_binary)),
        "-l", "127.0.0.1", "-p", str(socks_port),
        "-L", host, "-P", str(mgmt_address[1]),
        "-a", "admin:password", "-u", "user:ordinary",
    ]
    with subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as process:
        started = False
        try:
            deadline = monotonic() + 5
            while process.poll() is None:
                try:
                    with socket.create_connection(mgmt_address, timeout=0.25):
                        break
                except ConnectionRefusedError:
                    if monotonic() >= deadline:
                        pytest.fail("Management listener did not start within 5 seconds")
                    sleep(0.01)
            if process.poll() is not None:
                pytest.fail(process.stderr.read().decode(errors="replace"))
            started = True
            yield process, socks_port, mgmt_address
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                    raise
            if started:
                assert process.returncode == 0, process.stderr.read().decode(errors="replace")


@pytest.fixture
def management_proxy():
    with launch_proxy() as proxy:
        yield proxy


def line(stream):
    reply = stream.readline(1027)
    assert reply.endswith(b"\r\n"), reply
    assert len(reply) <= 1026
    return reply[:-2]


def body(stream):
    records = []
    while (record := line(stream)) != b".":
        assert not record.startswith(b".") or record.startswith(b"..")
        records.append(record[1:] if record.startswith(b"..") else record)
        assert len(records) <= 1000
    return records


@contextmanager
def session(address):
    with socket.create_connection(address, timeout=5) as peer, peer.makefile("rb") as stream:
        assert line(stream) == b"+OK S5MP/1 1.0.0 ready"
        yield peer, stream


def login(peer, stream):
    peer.sendall(b"LOGIN admin password\r\n")
    assert line(stream) == b"+OK welcome admin"


# FR-050, FR-052, NFR-013
@pytest.mark.parametrize("mode", list(Mode))
def test_request_line_limit_and_recovery(management_proxy, mode, rng):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        maximum = b" " * 506 + b"HELP\r\n"
        too_long = b" " * 507 + b"HELP\r\n"
        if mode is Mode.PIPELINED:
            send_chunked(peer, maximum + too_long + b"QUIT\r\n", mode, rng)
        else:
            send_chunked(peer, maximum, mode, rng)
        assert line(stream) == b"+OK"
        assert b"LOG [<n>]" in body(stream)
        if mode is not Mode.PIPELINED:
            send_chunked(peer, too_long, mode, rng)
        assert line(stream) == b"-ERR SYNTAX line too long"
        if mode is not Mode.PIPELINED:
            send_chunked(peer, b"QUIT\r\n", mode, rng)
        assert line(stream) == b"+OK bye"
        assert stream.read(1) == b""


# FR-042, FR-052, NFR-006, NFR-014
def test_login_failure_delay_is_per_address_and_isolated(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream), session(addr) as (other, other_stream):
        peer.sendall(b"LOGIN user ordinary\r\n")
        assert line(stream) == b"-ERR AUTH"
        started = monotonic()
        peer.sendall(b"LOGIN admin wrong\r\n")
        login(other, other_stream)
        assert line(stream) == b"-ERR AUTH"
        assert monotonic() - started >= 0.99
        started = monotonic()
        peer.sendall(b"LOGIN missing wrong\r\nHELP\r\n")
        assert line(stream) == b"-ERR AUTH"
        assert monotonic() - started >= 1.99
        assert stream.read(1) == b""


# FR-042, FR-043, FR-050, FR-052
def test_log_and_command_errors(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        peer.sendall(b"LOG\r\nMISSING\r\nLOGIN admin\r\nLOGIN admin wrong\r\n")
        assert line(stream).startswith(b"-ERR STATE ")
        assert line(stream) == b"-ERR UNKNOWN"
        assert line(stream).startswith(b"-ERR SYNTAX ")
        assert line(stream) == b"-ERR AUTH"
        login(peer, stream)
        peer.sendall(b"LOGIN admin password\r\nCREDS\r\nLOG 0\r\nLOG 1001\r\nLOG 1000\r\n")
        assert line(stream).startswith(b"-ERR STATE ")
        assert line(stream) == b"-ERR UNKNOWN"
        assert line(stream) == b"-ERR INVALID"
        assert line(stream) == b"-ERR INVALID"
        assert line(stream) == b"+OK 1 records"
        records = body(stream)
        assert len(records) == 1
        assert b"admin" in records[0] and b"auth-fail" in records[0]
        assert b"wrong" not in records[0] and b"password" not in records[0]


# FR-050, NFR-003, NFR-006
def test_connection_33_is_closed_without_greeting(management_proxy):
    _, _, addr = management_proxy
    with ExitStack() as stack:
        peers = [stack.enter_context(session(addr)) for _ in range(32)]
        with socket.create_connection(addr, timeout=5) as overflow:
            assert overflow.recv(1) == b""
        peer, stream = peers[0]
        login(peer, stream)


# FR-012, NFR-016
@pytest.mark.parametrize("stop_signal", [signal.SIGINT, signal.SIGTERM])
def test_shutdown_with_management_sessions_open(management_proxy, stop_signal):
    process, _, addr = management_proxy
    with session(addr) as (idle, idle_stream), session(addr) as (closing, closing_stream):
        login(idle, idle_stream)
        closing.sendall(b"QUIT\r\n")
        assert line(closing_stream) == b"+OK bye"
        with session(addr) as (delayed, delayed_stream):
            delayed.sendall(b"LOGIN admin wrong\r\n")
            assert line(delayed_stream) == b"-ERR AUTH"
            delayed.sendall(b"LOGIN admin wrong\r\n")
            # A reply from another connection proves the selector is active.
            idle.sendall(b"HELP\r\n")
            assert line(idle_stream) == b"+OK"
            assert body(idle_stream)
            process.send_signal(stop_signal)
            assert process.wait(timeout=5) == 0
            assert idle_stream.read(1) == b""
            assert closing_stream.read(1) == b""


# FR-050, NFR-011
def test_management_listener_accepts_ipv6():
    try:
        with socket.socket(socket.AF_INET6) as probe:
            probe.bind(("::1", 0))
    except OSError as error:
        pytest.skip(f"IPv6 loopback unavailable: {error}")
    with launch_proxy("::1") as (_, _, addr), session(addr) as (peer, stream):
        login(peer, stream)


# FR-020, FR-021, FR-022, FR-031, FR-034
def test_settings_and_metrics_commands(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        login(peer, stream)
        peer.sendall(b"SETTINGS\r\nGET max-clients\r\nGET missing\r\n"
                     b"SET missing 1\r\nSET max-clients 1x\r\n"
                     b"SET max-clients 010\r\nGET max-clients\r\n"
                     b"SET MAX-CLIENTS 10\r\nGET max-clients\r\nMETRICS\r\n")
        assert line(stream) == b"+OK"
        settings = body(stream)
        assert settings[:3] == [b"no-auth off", b"allow-loopback off", b"max-clients 1000"]
        assert settings[-1] == b"dissectors on"
        assert line(stream) == b"+OK 1000"
        assert line(stream) == b"-ERR UNKNOWN"
        assert line(stream) == b"-ERR UNKNOWN"
        assert line(stream) == b"-ERR INVALID"
        assert line(stream) == b"-ERR INVALID"
        assert line(stream) == b"+OK 1000"
        assert line(stream) == b"+OK max-clients 10"
        assert line(stream) == b"+OK 10"
        assert line(stream) == b"+OK"
        metrics = [record.split() for record in body(stream)]
        assert len(metrics) == 28
        assert all(value.isdigit() for _, value in metrics)
        assert dict(metrics)[b"mgmt_sessions_current"] == b"1"


# FR-030, FR-032, FR-033, FR-050, NFR-011
def test_user_commands_dot_stuffing_and_revocation(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        login(peer, stream)
        peer.sendall(b"USER ADD . user first-secret\r\n"
                     b"USER ADD .x user other-secret\r\n"
                     b"USER ADD . user duplicate\r\n"
                     b"USER ADD a:b user invalid\r\n"
                     b"USER PASSWD missing nowhere\r\n"
                     b"USER ROLE admin user\r\n"
                     b"USER DEL admin\r\n"
                     b"USER PASSWD .x final-secret\r\n"
                     b"USER ROLE .x admin\r\n"
                     b"USERS\r\nMETRICS USERS\r\n")
        assert [line(stream) for _ in range(9)] == [
            b"+OK", b"+OK", b"-ERR EXISTS", b"-ERR INVALID", b"-ERR NOTFOUND",
            b"-ERR DENIED", b"-ERR DENIED", b"+OK", b"+OK",
        ]
        assert line(stream) == b"+OK"
        assert [line(stream) for _ in range(5)] == [
            b".. user 0", b"..x admin 0", b"admin admin 0", b"user user 0", b".",
        ]
        assert line(stream) == b"+OK"
        assert body(stream) == [b". 0 0 0", b".x 0 0 0", b"admin 0 0 0", b"user 0 0 0"]

        with session(addr) as (victim, victim_stream):
            victim.sendall(b"LOGIN .x final-secret\r\n")
            assert line(victim_stream) == b"+OK welcome .x"
            peer.sendall(b"USER DEL .x\r\nUSER DEL .x\r\n")
            assert line(stream) == b"+OK closed 1 sessions"
            assert line(stream) == b"-ERR NOTFOUND"
            assert line(victim_stream) == b"-ERR AUTH revoked"
            assert victim_stream.read(1) == b""


# FR-030, NFR-003
def test_user_store_limit_is_reported_on_the_wire(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        login(peer, stream)
        # The default store has 256 slots, two of which are occupied by startup seeds.
        peer.sendall(b"".join(f"USER ADD fill{i} user pw\r\n".encode() for i in range(255)))
        assert [line(stream) for _ in range(254)] == [b"+OK"] * 254
        assert line(stream) == b"-ERR LIMIT"


# FR-050, NFR-008
def test_idle_timeout_notice_over_the_wire(management_proxy):
    _, _, addr = management_proxy
    with session(addr) as (peer, stream):
        login(peer, stream)
        peer.sendall(b"SET mgmt-idle-timeout 10\r\n")
        assert line(stream) == b"+OK mgmt-idle-timeout 10"
        started = monotonic()
        peer.settimeout(13)
        assert line(stream) == b"-ERR STATE idle timeout"
        assert monotonic() - started >= 9.9
        assert stream.read(1) == b""


# FR-043, NFR-006, NFR-015, NFR-025
def test_socks_echo_progresses_while_a_log_client_stops_reading(management_proxy, echo):
    _, socks_port, addr = management_proxy
    with session(addr) as (other, other_stream), session(addr) as (slow, slow_stream):
        login(other, other_stream)
        other.sendall(b"SET allow-loopback on\r\n")
        assert line(other_stream) == b"+OK allow-loopback on"
        with socket.create_connection(("127.0.0.1", socks_port), timeout=5) as socks:
            socks.sendall(greeting(b"\x02") + auth(b"user", b"ordinary") +
                          connect_ipv4(*echo.address))
            assert recv_exact(socks, 4, 1) == b"\x05\x02\x01\x00"
            assert read_reply(socks, 1).rep == 0

            slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 256)
            slow.sendall(b"LOGIN " + b"x" * 240 + b" wrong\r\n")
            assert line(slow_stream) == b"-ERR AUTH"
            login(slow, slow_stream)
            slow.sendall(b"LOG 1000\r\n" * 1000)
            assert line(slow_stream) == b"+OK 1 records"
            other.sendall(b"GET allow-loopback\r\n")
            assert line(other_stream) == b"+OK on"
            for _ in range(10):
                started = monotonic()
                socks.sendall(b"echo")
                assert recv_exact(socks, 4, 0.1) == b"echo"
                assert monotonic() - started <= 0.1
