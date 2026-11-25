"""Resource limits and failure paths (spec: Q5, M2, M4, W2, A2, A3, C3, C4)."""

import contextlib
import resource
import select
import socket
import threading
import time
from collections.abc import Callable

import pytest

from conftest import Server
from mqclient import push_cmd


def test_queue_message_limit(start_server: Callable[..., Server]) -> None:  # Q2, Q5
    server = start_server("-c", "3")
    c = server.client()
    for i in range(3):
        assert c.push(b"%d" % i) == b"OK\r\n"
    assert c.push(b"too many") == b"FULL\r\n"
    assert c.pop() == b"0"  # popping makes room again
    assert c.push(b"fits now") == b"OK\r\n"
    assert c.push(b"full again") == b"FULL\r\n"
    assert [c.pop() for _ in range(3)] == [b"1", b"2", b"fits now"]


def test_queue_byte_limit(start_server: Callable[..., Server]) -> None:  # Q5
    server = start_server("-b", "100", "-s", "60")
    c = server.client()
    assert c.push(b"a" * 60) == b"OK\r\n"
    assert c.push(b"b" * 41) == b"FULL\r\n"  # 60 + 41 > 100
    assert c.push(b"c" * 40) == b"OK\r\n"  # 60 + 40 == 100
    assert c.push(b"") == b"OK\r\n"  # an empty message adds no bytes, only a slot
    assert c.push(b"e") == b"FULL\r\n"  # the queue holds exactly 100 bytes
    assert c.pop() == b"a" * 60
    assert c.push(b"d" * 60) == b"OK\r\n"  # 40 + 60 == 100
    assert c.pop() == b"c" * 40
    assert c.pop() == b""
    assert c.pop() == b"d" * 60


def test_a_waiter_receives_a_message_even_if_the_queue_is_full(
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-c", "1")
    waiter, producer = server.client(), server.client()
    waiter.bpop_send()
    server.settle()
    assert producer.push(b"direct") == b"OK\r\n"  # handed off, not queued
    assert waiter.read_message() == b"direct"
    assert producer.push(b"queued") == b"OK\r\n"
    assert producer.push(b"full") == b"FULL\r\n"


def test_in_progress_limit_rejects_with_server_busy(
    start_server: Callable[..., Server],
) -> None:  # M2, M4
    server = start_server("-s", "100", "-i", "150")
    slow = server.client()
    slow.send(b"PUSH 100\r\n" + b"x" * 40)  # 100 bytes reserved, body incomplete
    server.settle()

    busy = server.client()
    busy.send(b"PUSH 60\r\n")  # 100 + 60 > 150
    assert busy.read_to_eof() == b"ERR server busy\r\n"

    fits = server.client()
    assert fits.push(b"y" * 50) == b"OK\r\n"  # 100 + 50 == 150

    slow.send(b"x" * 60 + b"\r\n")  # the first request completes normally
    slow.expect(b"OK\r\n")

    # The reservation is released once requests complete: the limit works again.
    again = server.client()
    assert again.push(b"z" * 100) == b"OK\r\n"
    assert [server.client().pop() for _ in range(3)] == [b"y" * 50, b"x" * 100, b"z" * 100]


def test_reservation_is_released_when_a_client_disconnects(
    start_server: Callable[..., Server],
) -> None:  # M4, E3
    server = start_server("-s", "100", "-i", "100")
    for _ in range(5):
        c = server.client()
        c.send(b"PUSH 100\r\nabc")  # reserves all of the limit
        server.settle(0.05)
        c.close()
        server.settle(0.05)
    ok = server.client()
    assert ok.push(b"w" * 100) == b"OK\r\n"  # nothing stayed reserved


def test_max_connections(start_server: Callable[..., Server]) -> None:  # A2
    server = start_server("-m", "3")
    held = [server.client() for _ in range(3)]
    for i, c in enumerate(held):
        assert c.push(b"%d" % i) == b"OK\r\n"

    extra = server.client()
    assert extra.read_to_eof() == b"ERR too many connections\r\n"
    for c in held:  # existing connections are not disturbed
        assert c.pop() is not None

    held[0].close()
    server.settle()
    again = server.client()  # a slot is free again
    assert again.push(b"x") == b"OK\r\n"


def test_slow_consumer_is_disconnected_at_the_output_limit(
    start_server: Callable[..., Server],
) -> None:  # W2
    msg_size, count = 1000, 12000  # about 12 MB, more than the socket buffers can hold
    server = start_server("-c", "20000", "-s", "4096", "-o", "64K")
    producer = server.client(timeout=30)
    batch = 500
    for _ in range(count // batch):
        producer.send(push_cmd(b"m" * msg_size) * batch)
        producer.expect(b"OK\r\n" * batch)

    # A consumer with a tiny receive buffer asks for everything and never reads.
    slow = socket.socket()
    slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    slow.connect(("127.0.0.1", server.port))
    slow.settimeout(10)
    slow.sendall(b"POP\r\n" * count)

    # The server cuts it off. Draining it ends in EOF or a reset, well before all
    # the replies could have been produced.
    received = 0
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        try:
            chunk = slow.recv(65536)
        except (ConnectionResetError, TimeoutError):
            break
        if not chunk:
            break
        received += len(chunk)
    else:
        pytest.fail("the slow consumer was never disconnected")
    slow.close()
    assert received < count * (msg_size + 12)

    # Other clients are unaffected, and the server still answers.
    other = server.client()
    assert other.push(b"alive") == b"OK\r\n"
    assert server.alive()


@pytest.mark.stress
def test_fast_producer_does_not_starve_another_client(server: Server) -> None:  # C4
    producer = server.client(timeout=30)
    producer.sock.settimeout(None)
    stop = threading.Event()
    chunk = push_cmd(b"p" * 100) * 300  # most of these get FULL: fine, it is load

    def flood() -> None:
        try:
            while not stop.is_set():
                producer.sock.sendall(chunk)
        except OSError:
            pass

    def drain() -> None:  # keep reading replies so the flood keeps flowing
        try:
            while not stop.is_set():
                ready, _, _ = select.select([producer.sock], [], [], 0.2)
                if ready and not producer.sock.recv(1 << 20):
                    return
        except OSError:
            pass

    threads = [threading.Thread(target=flood), threading.Thread(target=drain)]
    for t in threads:
        t.start()
    try:
        time.sleep(0.3)
        other = server.client(timeout=5)
        start = time.monotonic()
        other.send(b"POP\r\n")
        other.read_message()
        assert time.monotonic() - start < 2.0
    finally:
        stop.set()
        with contextlib.suppress(OSError):
            producer.sock.shutdown(socket.SHUT_RDWR)  # unblocks both threads
        for t in threads:
            t.join(10)


@pytest.mark.stress
def test_a_thousand_clients_at_once(start_server: Callable[..., Server]) -> None:
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    if soft < 2200:
        try:
            resource.setrlimit(resource.RLIMIT_NOFILE, (min(hard, 4096), hard))
        except (ValueError, OSError):
            pytest.skip("cannot raise the fd limit for this test")
        if resource.getrlimit(resource.RLIMIT_NOFILE)[0] < 2200:
            pytest.skip("fd limit too low")
    server = start_server("-m", "1200")
    clients = [server.client(timeout=30) for _ in range(1000)]
    for i, c in enumerate(clients):
        c.send(push_cmd(b"%d" % i) + b"POP\r\n")
    for c in clients:
        c.expect(b"OK\r\n")
        assert c.read_message().isdigit()
    assert server.client().pop() is None


def _cpu_used_over(server: Server, seconds: float) -> float:
    before = server.cpu_seconds()
    time.sleep(seconds)
    return server.cpu_seconds() - before


def test_idle_server_does_not_use_cpu(server: Server) -> None:  # C3
    idle = server.client()
    assert idle.push(b"x") == b"OK\r\n"
    assert idle.pop() == b"x"
    waiter = server.client()
    waiter.send(b"BPOP\r\n")  # parked: must not spin either
    server.settle()
    assert _cpu_used_over(server, 1.0) < 0.2


def test_waiter_with_a_full_input_buffer_does_not_spin(server: Server) -> None:  # B8, C3
    waiter = server.client()
    waiter.send(b"BPOP\r\n" + b"POP\r\n" * 30000)  # more than the server will read
    server.settle(0.3)
    assert _cpu_used_over(server, 1.0) < 0.2


def test_out_of_file_descriptors_does_not_spin(  # A3
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-m", "50", nofile=64)
    held = [server.client() for _ in range(5)]
    for c in held:
        assert c.push(b"x") == b"OK\r\n"

    # Lower the server's fd limit below what it already uses plus what we ask for.
    try:
        resource.prlimit(server.proc.pid, resource.RLIMIT_NOFILE, (16, 16))
    except (PermissionError, OSError) as e:
        pytest.skip(f"cannot change the server's fd limit: {e}")

    extra: list[socket.socket] = []
    for _ in range(30):
        s = socket.socket()
        s.settimeout(2)
        with contextlib.suppress(OSError):
            s.connect(("127.0.0.1", server.port))
        extra.append(s)
    time.sleep(0.3)

    assert server.alive()
    assert _cpu_used_over(server, 1.0) < 0.3  # not spinning on the listening socket
    for c in held:  # connections accepted earlier still work
        assert c.pop() == b"x"
    for s in extra:
        s.close()
    server.settle(0.3)

    # Back to normal once the pressure is gone.
    prompt = server.client()
    assert prompt.push(b"recovered") == b"OK\r\n"
    assert "out of file descriptors" in server.log_text()
