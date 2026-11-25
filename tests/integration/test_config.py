"""Command line and startup checks (spec: G1-G3, S10)."""

import resource
import subprocess
from collections.abc import Callable

import pytest

from conftest import SERVER_BIN, Server


def run(*args: str, nofile: int | None = None) -> subprocess.CompletedProcess[str]:
    def limit() -> None:
        if nofile is not None:
            resource.setrlimit(resource.RLIMIT_NOFILE, (nofile, nofile))

    return subprocess.run(
        [str(SERVER_BIN), *args],
        capture_output=True,
        text=True,
        timeout=10,
        check=False,
        preexec_fn=limit,  # noqa: PLW1509
    )


def test_help() -> None:
    r = run("-h")
    assert r.returncode == 0
    assert "usage: mq-server" in r.stdout


@pytest.mark.parametrize(
    "args",
    [
        ("-x",),  # unknown option
        ("stray",),  # unexpected argument
        ("-p", "70000"),
        ("-p", "abc"),
        ("-p", "-1"),
        ("-m", "0"),
        ("-c", "0"),
        ("-b", "0"),
        ("-s", "12x"),
        ("-t", ""),
        ("-m", "99999999999999999999999999"),
    ],
)
def test_invalid_options_exit_with_status_2(args: tuple[str, ...]) -> None:  # G1
    r = run(*args)
    assert r.returncode == 2, r.stderr
    assert r.stderr.strip()  # it says what is wrong


@pytest.mark.parametrize(
    ("args", "mention"),
    [
        (("-b", "512K"), "max_queue_bytes"),  # below the default max message size of 1M
        (("-i", "512K"), "max_inflight_bytes"),
        (("-o", "1M"), "out_limit"),  # no room for a maximum-size reply
        (("-s", "4M", "-b", "64M", "-i", "64M", "-o", "4M"), "out_limit"),
    ],
)
def test_inconsistent_limits_are_rejected(args: tuple[str, ...], mention: str) -> None:  # G2
    r = run(*args)
    assert r.returncode == 2, r.stderr
    assert mention in r.stderr


def test_max_connections_above_the_fd_limit_is_rejected() -> None:  # G3
    r = run("-m", "100", nofile=64)
    assert r.returncode == 2, r.stderr
    assert "ulimit -n" in r.stderr
    assert "64" in r.stderr


def test_max_connections_that_fits_the_fd_limit_starts(  # G3
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-m", "50", nofile=64)
    assert server.client().push(b"x") == b"OK\r\n"


def test_size_suffixes_are_understood(start_server: Callable[..., Server]) -> None:
    server = start_server("-s", "2K", "-b", "1M", "-i", "1M", "-o", "1M")
    c = server.client()
    assert c.push(b"a" * 2048) == b"OK\r\n"
    c.send(b"PUSH 2049\r\n")
    assert c.read_to_eof() == b"ERR message too large\r\n"


def test_port_in_use_is_a_startup_failure(start_server: Callable[..., Server]) -> None:  # S10
    first = start_server()
    r = run("-p", str(first.port))
    assert r.returncode == 1, r.stderr
    assert "bind" in r.stderr


def test_invalid_bind_address_is_a_startup_failure() -> None:  # S10
    r = run("-a", "not-an-address", "-p", "0")
    assert r.returncode == 1, r.stderr
    assert "invalid IPv4 address" in r.stderr
