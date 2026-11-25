"""TCP half-close and EOF handling (spec: C7, C8, E3)."""

from conftest import Server
from mqclient import message, push_cmd


def test_replies_are_delivered_after_half_close(server: Server) -> None:  # C7
    c = server.client()
    c.send(push_cmd(b"one") + b"POP\r\n")
    c.half_close()
    c.expect(b"OK\r\n" + message(b"one"))
    c.expect_eof()


def test_half_close_with_many_pipelined_commands(server: Server) -> None:  # C7
    c = server.client()
    c.send((push_cmd(b"x") + b"POP\r\n") * 200)
    c.half_close()
    c.expect((b"OK\r\n" + message(b"x")) * 200)
    c.expect_eof()


def test_incomplete_command_at_eof_is_not_run(server: Server) -> None:  # C7, E3
    c = server.client()
    c.send(b"PUSH 10\r\nabc")
    c.half_close()
    c.expect_eof()
    assert server.client().pop() is None


def test_incomplete_header_at_eof_is_not_run(server: Server) -> None:  # C7
    c = server.client()
    c.send(b"POP")  # no line ending, so not a complete command
    c.half_close()
    c.expect_eof()


def test_complete_commands_run_even_if_a_partial_one_follows(server: Server) -> None:  # C7
    c = server.client()
    c.send(push_cmd(b"done") + b"PUSH 5\r\nab")
    c.half_close()
    c.expect(b"OK\r\n")
    c.expect_eof()
    assert server.client().pop() == b"done"


def test_bpop_with_a_queued_message_works_with_half_close(server: Server) -> None:  # B1, C7
    producer = server.client()
    assert producer.push(b"waiting for you") == b"OK\r\n"
    c = server.client()
    c.send(b"BPOP\r\n")
    c.half_close()
    c.expect(message(b"waiting for you"))
    c.expect_eof()


def test_bpop_on_an_empty_queue_does_not_park_after_eof(server: Server) -> None:  # C7, C8
    c = server.client()
    c.send(b"BPOP\r\n")
    c.half_close()
    c.expect_eof()
    # Nothing is parked, so a later push is queued and not lost.
    producer = server.client()
    assert producer.push(b"x") == b"OK\r\n"
    assert server.client().pop() == b"x"


def test_earlier_replies_arrive_before_a_bpop_that_cannot_be_served(server: Server) -> None:
    c = server.client()
    c.send(push_cmd(b"a") + b"POP\r\nBPOP\r\n")
    c.half_close()
    c.expect(b"OK\r\n" + message(b"a"))
    c.expect_eof()


def test_full_close_after_commands_still_runs_them(server: Server) -> None:  # C7
    c = server.client()
    c.send(push_cmd(b"kept"))
    c.close()
    server.settle()
    assert server.client().pop() == b"kept"
