"""RFC 1929 authentication (FR-002, FR-010, FR-042)."""

import time

import pytest

from harness.chunking import Mode, recv_exact, send_chunked
from harness.client import (
    authenticate,
    budget,
    choose_method,
    connected,
    finished,
    record_count,
    wait_records,
)


def _selected(sock, mode, rng) -> None:
    assert choose_method(sock, b"\x02", mode, rng) == b"\x05\x02"


def _record(proxy, previous: int) -> str:
    return " ".join(wait_records(proxy, previous))


# FR-010
@pytest.mark.parametrize("mode", list(Mode))
def test_bad_version(proxy, mode, rng):
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        send_chunked(sock, b"\x02", mode, rng)
        with pytest.raises(EOFError):
            recv_exact(sock, 2, budget(2))


# FR-010, FR-042
@pytest.mark.parametrize("mode", list(Mode))
def test_empty_user(proxy, mode, rng):
    before = record_count(proxy)
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        assert authenticate(sock, b"", b"secret", mode, rng) == b"\x01\x01"
        finished(sock)
    record = _record(proxy, before)
    assert "auth-fail" in record
    assert "secret" not in record


# FR-010, FR-042
@pytest.mark.parametrize("mode", list(Mode))
def test_empty_password(proxy, mode, rng):
    before = record_count(proxy)
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        assert authenticate(sock, b"user", b"", mode, rng) == b"\x01\x01"
        finished(sock)
    record = _record(proxy, before)
    assert "auth-fail" in record and " user " in f" {record} "


# FR-002, FR-010, FR-042
@pytest.mark.parametrize("mode", list(Mode))
def test_bad_password_immediate(proxy, mode, rng):
    before = record_count(proxy)
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        started = time.monotonic()
        reply = authenticate(sock, b"user", b"wrong-password", mode, rng)
        assert reply == b"\x01\x01"
        assert time.monotonic() - started < budget(1)
        finished(sock)
    record = _record(proxy, before)
    assert "auth-fail" in record and " user " in f" {record} "
    assert "wrong-password" not in record


# FR-002, FR-010
@pytest.mark.parametrize("mode", list(Mode))
def test_reply_version(proxy, mode, rng):
    user, password = proxy.user
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        failure = authenticate(sock, b"user", b"wrong-password", mode, rng)
        assert failure[0] == 0x01 and failure == b"\x01\x01"
        finished(sock)
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        success = authenticate(sock, user.encode(), password.encode(), mode, rng)
        assert success == b"\x01\x00"


# FR-010
@pytest.mark.parametrize("mode", list(Mode))
def test_max_lengths(proxy_with, mode, rng):
    proxy = proxy_with({"io-buffer-size": "512"})
    user, password = b"u" * 255, b"p" * 255
    before = record_count(proxy)
    with connected(proxy) as sock:
        _selected(sock, mode, rng)
        assert authenticate(sock, user, password, mode, rng) == b"\x01\x01"
        finished(sock)
    assert password.decode() not in _record(proxy, before)
