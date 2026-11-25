"""Graceful shutdown on SIGINT and SIGTERM (spec: S1-S10).

These tests send signals to the server, so they are skipped where the
environment does not allow that.
"""

import signal
import socket
import time
from collections.abc import Callable

import pytest

from conftest import Server
from mqclient import message, push_cmd

pytestmark = [pytest.mark.signals, pytest.mark.usefixtures("needs_signals")]


def assert_clean_exit(server: Server, timeout: float = 5.0) -> None:
    assert server.wait_exit(timeout) == 0, server.log_text()  # S10
    server._reader.join(5)
    assert "BUG:" not in server.log_text()  # S9: nothing left allocated


@pytest.mark.parametrize("sig", [signal.SIGTERM, signal.SIGINT])
def test_idle_server_exits_with_status_zero(server: Server, sig: signal.Signals) -> None:  # S1, S10
    server.send_signal(sig)
    assert_clean_exit(server)


def test_connected_clients_see_eof(server: Server) -> None:  # S4
    idle = server.client()
    assert idle.push(b"x") == b"OK\r\n"
    server.send_signal(signal.SIGTERM)
    idle.expect_eof()
    assert_clean_exit(server)


def test_waiter_is_told_the_server_is_shutting_down(server: Server) -> None:  # S4
    waiter = server.client()
    waiter.bpop_send()
    server.settle()
    server.send_signal(signal.SIGTERM)
    waiter.expect(b"ERR shutting down\r\n")
    waiter.expect_eof()
    assert_clean_exit(server)


def test_queued_messages_are_discarded_and_counted(server: Server) -> None:  # S5
    c = server.client()
    for i in range(7):
        assert c.push(b"m%d" % i) == b"OK\r\n"
    server.send_signal(signal.SIGTERM)
    assert_clean_exit(server)
    assert "discarded 7 queued message(s)" in server.log_text()


def test_listener_is_closed_at_once(server: Server) -> None:  # S2
    held = server.client()
    server.send_signal(signal.SIGTERM)
    held.expect_eof()
    assert_clean_exit(server)
    with pytest.raises(OSError):
        socket.create_connection(("127.0.0.1", server.port), timeout=1)


def test_replies_already_produced_are_flushed(server: Server) -> None:  # S3, S6
    c = server.client()
    assert c.push(b"hello") == b"OK\r\n"
    c.send(b"POP\r\n")
    c.expect(message(b"hello"))
    server.send_signal(signal.SIGTERM)
    c.expect_eof()
    assert_clean_exit(server)


def test_a_client_that_never_reads_cannot_delay_shutdown_forever(  # S6, S7
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-c", "20000", "-s", "4096", "-o", "64M", "-t", "500")
    producer = server.client(timeout=30)
    for _ in range(24):
        producer.send(push_cmd(b"m" * 1000) * 500)
        producer.expect(b"OK\r\n" * 500)

    stuck = socket.socket()
    stuck.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    stuck.connect(("127.0.0.1", server.port))
    stuck.sendall(b"POP\r\n" * 10000)  # about 10 MB of replies that nobody reads
    server.settle(0.5)

    start = time.monotonic()
    server.send_signal(signal.SIGTERM)
    assert_clean_exit(server, timeout=5)
    elapsed = time.monotonic() - start
    stuck.close()
    assert 0.3 < elapsed < 3.0, elapsed  # it waited for the deadline, but not much longer
    assert "dropped 1 connection(s) with unsent output" in server.log_text()  # S7


def test_second_signal_skips_the_grace_period(  # S8
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-c", "20000", "-s", "4096", "-o", "64M", "-t", "20000")
    producer = server.client(timeout=30)
    for _ in range(24):
        producer.send(push_cmd(b"m" * 1000) * 500)
        producer.expect(b"OK\r\n" * 500)
    stuck = socket.socket()
    stuck.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    stuck.connect(("127.0.0.1", server.port))
    stuck.sendall(b"POP\r\n" * 10000)
    server.settle(0.5)

    server.send_signal(signal.SIGTERM)
    time.sleep(0.3)
    assert server.alive()  # waiting for the stuck client, as it should
    start = time.monotonic()
    server.send_signal(signal.SIGINT)
    assert_clean_exit(server, timeout=5)
    assert time.monotonic() - start < 3.0
    stuck.close()
