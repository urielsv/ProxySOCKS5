"""Seed and loopback destination fixtures shared by conformance tests."""

import os
import random
import secrets
import socket

import pytest

from harness.mgmt import apply_settings
from harness.mocks import Echo, Reset, Silent, Sink, Source
from harness.proxy import ProxyProcess, time_scale

_seed_key = pytest.StashKey[int]()


def pytest_configure(config):
    value = os.environ.get("CONFORMANCE_SEED")
    try:
        config.stash[_seed_key] = int(value, 10) if value is not None else secrets.randbits(64)
    except ValueError as error:
        raise pytest.UsageError("CONFORMANCE_SEED must be a decimal integer") from error


def pytest_report_header(config):
    return f"CONFORMANCE_SEED={config.stash[_seed_key]}"


@pytest.fixture(scope="session")
def seed(pytestconfig):
    return pytestconfig.stash[_seed_key]


@pytest.fixture
def rng(seed):
    return random.Random(seed)


def _mock_fixture(name, factory, family):
    @pytest.fixture(name=name)
    def fixture():
        try:
            mock = factory(family=family)
        except OSError as error:
            pytest.fail(f"Could not start loopback fixture {name}: {error}", pytrace=False)
        try:
            yield mock
        finally:
            mock.close()

    return fixture


def _source(family):
    return Source(b"abc", family=family)


@pytest.fixture(scope="session")
def proxy_with():
    """A running proxy per settings dict. Tests must not change a cached proxy."""
    running = []

    def launch(settings):
        key = tuple(sorted(settings.items()))
        for cached, proc in running:
            if cached == key:
                return proc
        proc = ProxyProcess()
        try:
            proc.start(5 * time_scale())
            apply_settings(proc.mgmt, proc.admin, dict(settings))
        except BaseException:
            proc.stop()
            raise
        running.append((key, proc))
        return proc

    yield launch
    errors = []
    for _, proc in reversed(running):
        try:
            proc.stop()
        except BaseException as error:
            errors.append(error)
    if errors:
        raise errors[0]


@pytest.fixture(scope="session")
def proxy(proxy_with):
    return proxy_with({"allow-loopback": "on"})


@pytest.fixture
def fresh_proxy():
    proc = ProxyProcess()
    try:
        proc.start(5 * time_scale())
        yield proc
    finally:
        proc.stop()


echo = _mock_fixture("echo", Echo, socket.AF_INET)
sink = _mock_fixture("sink", Sink, socket.AF_INET)
source = _mock_fixture("source", _source, socket.AF_INET)
silent = _mock_fixture("silent", Silent, socket.AF_INET)
reset = _mock_fixture("reset", Reset, socket.AF_INET)
echo_v6 = _mock_fixture("echo_v6", Echo, socket.AF_INET6)
sink_v6 = _mock_fixture("sink_v6", Sink, socket.AF_INET6)
source_v6 = _mock_fixture("source_v6", _source, socket.AF_INET6)
silent_v6 = _mock_fixture("silent_v6", Silent, socket.AF_INET6)
reset_v6 = _mock_fixture("reset_v6", Reset, socket.AF_INET6)
