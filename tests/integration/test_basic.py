"""PUSH, POP, QUIT and the simplest error replies (spec: Q1, Q2, E2)."""

from conftest import Server
from mqclient import CRLF, message, push_cmd


def test_push_then_pop(server: Server) -> None:
    c = server.client()
    c.send(b"PUSH 5\r\nhello\r\n")
    c.expect(b"OK\r\n")
    c.send(b"POP\r\n")
    c.expect(b"MSG 5\r\nhello\r\n")
    c.send(b"POP\r\n")
    c.expect(b"EMPTY\r\n")


def test_binary_payload_round_trips(server: Server) -> None:
    payload = bytes(range(256)) + b"\r\n\x00\r\n" + bytes(range(255, -1, -1))
    c = server.client()
    assert c.push(payload) == b"OK\r\n"
    assert c.pop() == payload


def test_zero_length_message(server: Server) -> None:
    c = server.client()
    assert c.push(b"") == b"OK\r\n"
    c.send(b"POP\r\n")
    c.expect(b"MSG 0\r\n\r\n")


def test_messages_come_out_in_push_order(server: Server) -> None:  # Q1
    c = server.client()
    for i in range(20):
        assert c.push(b"msg-%d" % i) == b"OK\r\n"
    assert [c.pop() for _ in range(20)] == [b"msg-%d" % i for i in range(20)]
    assert c.pop() is None


def test_queue_is_shared_and_outlives_connections(server: Server) -> None:  # Q2
    producer = server.client()
    assert producer.push(b"first") == b"OK\r\n"
    assert producer.push(b"second") == b"OK\r\n"
    producer.close()

    server.settle()
    consumer = server.client()
    assert consumer.pop() == b"first"
    other = server.client()
    assert other.pop() == b"second"


def test_quit(server: Server) -> None:
    c = server.client()
    c.send(b"QUIT\r\n")
    c.expect(b"OK\r\n")
    c.expect_eof()


def test_commands_after_quit_are_not_run(server: Server) -> None:
    c = server.client()
    c.send(b"QUIT\r\n" + push_cmd(b"x"))
    c.expect(b"OK\r\n")
    c.expect_eof()
    assert server.client().pop() is None


def test_unknown_command_keeps_the_connection_open(server: Server) -> None:  # E2
    c = server.client()
    c.send(b"HELLO\r\n")
    c.expect(b"ERR unknown command\r\n")
    c.send(b"pop\r\n")  # commands are case-sensitive
    c.expect(b"ERR unknown command\r\n")
    c.send(b"\r\n")
    c.expect(b"ERR unknown command\r\n")
    assert c.push(b"still works") == b"OK\r\n"


def test_commands_with_extra_arguments_are_rejected(server: Server) -> None:
    c = server.client()
    for cmd in (b"POP now", b"BPOP 1", b"QUIT please"):
        c.send(cmd + CRLF)
        c.expect(b"ERR bad arguments\r\n")
    assert c.pop() is None


def test_bare_newlines_are_accepted(server: Server) -> None:
    c = server.client()
    c.send(b"PUSH 2\nhi\nPOP\n")
    c.expect(b"OK\r\n" + message(b"hi"))  # replies always use CRLF


def test_two_consumers_never_get_the_same_message(server: Server) -> None:  # Q4
    producer = server.client()
    for i in range(10):
        assert producer.push(b"%d" % i) == b"OK\r\n"
    a, b = server.client(), server.client()
    got = []
    for _ in range(5):
        got.append(a.pop())
        got.append(b.pop())
    assert sorted(got, key=lambda m: int(m or b"-1")) == [b"%d" % i for i in range(10)]
    assert a.pop() is None
