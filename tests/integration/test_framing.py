"""Framing, partial input, pipelining and malformed requests (spec: C5, C6, E1, E3)."""

from collections.abc import Callable

from conftest import Server
from mqclient import message, push_cmd


def test_command_split_into_single_bytes(server: Server) -> None:  # C5
    c = server.client()
    stream = push_cmd(b"hello") + b"POP\r\n" + push_cmd(b"a\r\nb") + b"BPOP\r\n"
    c.send_slowly(stream, every=1, pause=0.001)
    c.expect(b"OK\r\n" + message(b"hello") + b"OK\r\n" + message(b"a\r\nb"))


def test_payload_split_across_many_writes(server: Server) -> None:
    payload = bytes(range(256)) * 40
    c = server.client()
    c.send(b"PUSH %d\r\n" % len(payload))
    c.send_slowly(payload, every=700, pause=0.002)
    c.send(b"\r\n")
    c.expect(b"OK\r\n")
    assert c.pop() == payload


def test_pipelined_commands_reply_in_order(server: Server) -> None:  # C5, C6
    c = server.client()
    c.send((push_cmd(b"abc") + b"POP\r\n") * 100)
    c.expect((b"OK\r\n" + message(b"abc")) * 100)


def test_many_pushes_then_many_pops_in_one_write(server: Server) -> None:
    c = server.client()
    count = 500
    c.send(b"".join(push_cmd(b"%d" % i) for i in range(count)) + b"POP\r\n" * count)
    c.expect(b"OK\r\n" * count)
    c.expect(b"".join(message(b"%d" % i) for i in range(count)))


def test_large_payload_up_to_the_limit(server: Server) -> None:
    payload = b"x" * (1024 * 1024)  # the default max_message_size
    c = server.client(timeout=15)
    assert c.push(payload) == b"OK\r\n"
    assert c.pop() == payload


def test_payload_over_the_limit_is_rejected(server: Server) -> None:  # E1, M1
    c = server.client()
    c.send(b"PUSH %d\r\n" % (1024 * 1024 + 1))
    assert c.read_to_eof() == b"ERR message too large\r\n"
    # The server carries on with other clients.
    assert server.client().push(b"ok") == b"OK\r\n"


def test_huge_declared_length_is_rejected(server: Server) -> None:
    c = server.client()
    c.send(b"PUSH 99999999999999999999999999999\r\n")
    assert c.read_to_eof() == b"ERR message too large\r\n"


def test_line_too_long(server: Server) -> None:  # E1
    c = server.client()
    c.send(b"A" * 200)  # no newline
    assert c.read_to_eof() == b"ERR line too long\r\n"
    assert server.client().push(b"ok") == b"OK\r\n"


def test_bad_length(server: Server) -> None:  # E1
    for cmd in (b"PUSH\r\n", b"PUSH x\r\n", b"PUSH -1\r\n", b"PUSH 1 2\r\n"):
        c = server.client()
        c.send(cmd)
        assert c.read_to_eof() == b"ERR bad length\r\n", cmd


def test_bad_payload_terminator(server: Server) -> None:  # E1
    c = server.client()
    c.send(b"PUSH 2\r\nhiXX")
    assert c.read_to_eof() == b"ERR bad payload terminator\r\n"
    assert server.client().pop() is None  # nothing was queued


def test_disconnect_in_the_middle_of_a_body(server: Server) -> None:  # E3
    c = server.client()
    c.send(b"PUSH 100\r\nabc")
    c.close()
    server.settle()
    d = server.client()
    assert d.pop() is None  # the partial message was never queued
    assert d.push(b"fine") == b"OK\r\n"
    assert server.alive()


def test_disconnect_in_the_middle_of_a_header(server: Server) -> None:  # E3
    c = server.client()
    c.send(b"PUS")
    c.close()
    server.settle()
    assert server.client().pop() is None
    assert server.alive()


def test_reset_connection_in_the_middle_of_a_body(server: Server) -> None:  # C9
    c = server.client()
    c.send(b"PUSH 100\r\nabc")
    c.reset()
    server.settle()
    assert server.client().pop() is None
    assert server.alive()


def test_fatal_error_does_not_disturb_other_connections(
    start_server: Callable[..., Server],
) -> None:
    server = start_server("-s", "100")
    good = server.client()
    bad = server.client()
    assert good.push(b"before") == b"OK\r\n"
    bad.send(b"PUSH 101\r\n")
    assert bad.read_to_eof() == b"ERR message too large\r\n"
    assert good.pop() == b"before"
