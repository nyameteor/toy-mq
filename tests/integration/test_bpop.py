"""BPOP, handoff and waiter bookkeeping (spec: B1-B8, C6, C8)."""

from conftest import Server
from mqclient import message, push_cmd


def test_bpop_returns_a_queued_message_at_once(server: Server) -> None:  # B1
    c = server.client()
    assert c.push(b"ready") == b"OK\r\n"
    c.bpop_send()
    assert c.read_message() == b"ready"


def test_bpop_waits_for_a_push(server: Server) -> None:  # B2, B4
    consumer, producer = server.client(), server.client()
    consumer.bpop_send()
    consumer.expect_silence(0.2)  # parked, not answered

    assert producer.push(b"hello") == b"OK\r\n"
    assert consumer.read_message() == b"hello"
    assert producer.pop() is None  # the message went to the waiter, not the queue


def test_waiters_are_served_in_order(server: Server) -> None:  # B3
    waiters = [server.client() for _ in range(3)]
    for w in waiters:
        w.bpop_send()
        server.settle()  # make sure this one is parked before the next
    producer = server.client()
    for i in range(3):
        assert producer.push(b"%d" % i) == b"OK\r\n"
    for i, w in enumerate(waiters):
        assert w.read_message() == b"%d" % i


def test_pop_does_not_take_a_message_meant_for_a_waiter(server: Server) -> None:  # B5
    waiter, other = server.client(), server.client()
    waiter.bpop_send()
    server.settle()
    assert other.pop() is None
    waiter.expect_silence(0.1)
    assert other.push(b"for the waiter") == b"OK\r\n"
    assert waiter.read_message() == b"for the waiter"


def test_commands_after_bpop_wait_until_it_is_answered(server: Server) -> None:  # C6, B8
    consumer, producer = server.client(), server.client()
    consumer.send(b"BPOP\r\n" + push_cmd(b"second"))
    consumer.expect_silence(0.2)
    assert producer.push(b"first") == b"OK\r\n"
    consumer.expect(message(b"first") + b"OK\r\n")  # the buffered PUSH ran after the handoff
    assert producer.pop() == b"second"


def test_a_waiter_can_wait_again(server: Server) -> None:
    consumer, producer = server.client(), server.client()
    consumer.send(b"BPOP\r\nBPOP\r\n")
    server.settle()
    assert producer.push(b"a") == b"OK\r\n"
    assert consumer.read_message() == b"a"
    consumer.expect_silence(0.2)  # the second BPOP is now parked
    assert producer.push(b"b") == b"OK\r\n"
    assert consumer.read_message() == b"b"


def test_closed_waiter_does_not_receive_a_message(server: Server) -> None:  # B7, C8
    gone, alive, producer = server.client(), server.client(), server.client()
    gone.bpop_send()
    server.settle()
    alive.bpop_send()
    server.settle()

    gone.close()
    server.settle()  # let the server see the close before the push (otherwise see Q4)
    assert producer.push(b"x") == b"OK\r\n"
    assert alive.read_message() == b"x"


def test_message_is_kept_when_the_only_waiter_closed(server: Server) -> None:  # B7
    gone, producer = server.client(), server.client()
    gone.bpop_send()
    server.settle()
    gone.close()
    server.settle()

    assert producer.push(b"keep me") == b"OK\r\n"
    assert server.client().pop() == b"keep me"


def test_waiter_that_half_closes_is_dropped(server: Server) -> None:  # C8
    waiter, producer = server.client(), server.client()
    waiter.bpop_send()
    server.settle()
    waiter.half_close()
    waiter.expect_eof()  # the server gave up on it and closed

    assert producer.push(b"x") == b"OK\r\n"
    assert server.client().pop() == b"x"


def test_waiter_reset_is_dropped(server: Server) -> None:  # C9
    waiter, producer = server.client(), server.client()
    waiter.bpop_send()
    server.settle()
    waiter.reset()
    server.settle()
    assert producer.push(b"x") == b"OK\r\n"
    assert server.client().pop() == b"x"


def test_many_waiters_each_get_one_message(server: Server) -> None:
    waiters = [server.client() for _ in range(50)]
    for w in waiters:
        w.bpop_send()
        server.settle(0.01)
    server.settle()
    producer = server.client()
    producer.send(b"".join(push_cmd(b"%d" % i) for i in range(50)))
    producer.expect(b"OK\r\n" * 50)
    for i, w in enumerate(waiters):
        assert w.read_message() == b"%d" % i


def test_waiter_input_over_the_buffer_limit_is_held_back(server: Server) -> None:  # B8
    consumer, producer = server.client(), server.client()
    # A BPOP followed by far more input than the server will buffer for a waiter.
    n = 30000  # 150 KB, well over the 64 KiB the server holds for a waiter
    consumer.send(b"BPOP\r\n")
    consumer.send(b"POP\r\n" * n)
    server.settle(0.3)
    assert producer.push(b"x") == b"OK\r\n"
    consumer.expect(message(b"x") + b"EMPTY\r\n" * n)  # all of it is handled, in order
