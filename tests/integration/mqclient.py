"""A small raw-socket client for mq-server tests.

It uses plain sockets so a test controls exactly which bytes are sent and when:
split writes, pipelining, half-close, abrupt close. It never relies on `nc`.
"""

from __future__ import annotations

import select
import socket
import struct
import time

CRLF = b"\r\n"


class Client:
    def __init__(self, port: int, host: str = "127.0.0.1", timeout: float = 5.0) -> None:
        self.timeout = timeout
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.buf = bytearray()
        self.eof = False

    # ---- sending ---------------------------------------------------------

    def send(self, data: bytes) -> None:
        self.sock.sendall(data)

    def send_slowly(self, data: bytes, every: int = 1, pause: float = 0.002) -> None:
        """Send `every` bytes at a time with a pause, so the server sees split reads."""
        for i in range(0, len(data), every):
            self.sock.sendall(data[i : i + every])
            time.sleep(pause)

    def half_close(self) -> None:
        """Stop sending, but keep receiving (TCP half-close)."""
        self.sock.shutdown(socket.SHUT_WR)

    def close(self) -> None:
        self.sock.close()

    def reset(self) -> None:
        """Abort the connection: close() with a zero linger time sends a RST."""
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        self.sock.close()

    # ---- receiving -------------------------------------------------------

    def _fill(self, deadline: float) -> bool:
        """Reads once. Returns False on EOF or reset."""
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"timed out; have {bytes(self.buf)!r}")
        self.sock.settimeout(remaining)
        try:
            chunk = self.sock.recv(65536)
        except TimeoutError:
            raise TimeoutError(f"timed out; have {bytes(self.buf)!r}") from None
        except ConnectionResetError:
            self.eof = True
            return False
        if not chunk:
            self.eof = True
            return False
        self.buf += chunk
        return True

    def recv_exact(self, n: int) -> bytes:
        deadline = time.monotonic() + self.timeout
        while len(self.buf) < n:
            if not self._fill(deadline):
                raise EOFError(f"closed after {bytes(self.buf)!r}, wanted {n} bytes")
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def expect(self, data: bytes) -> None:
        got = self.recv_exact(len(data))
        assert got == data, f"expected {data!r}, got {got!r}"

    def recv_line(self) -> bytes:
        """One line including its CRLF."""
        deadline = time.monotonic() + self.timeout
        while True:
            i = self.buf.find(CRLF)
            if i >= 0:
                out = bytes(self.buf[: i + 2])
                del self.buf[: i + 2]
                return out
            if not self._fill(deadline):
                raise EOFError(f"closed after {bytes(self.buf)!r}, wanted a line")

    def read_to_eof(self) -> bytes:
        """Everything the server sends until it closes the connection."""
        deadline = time.monotonic() + self.timeout
        while not self.eof:
            self._fill(deadline)
        out = bytes(self.buf)
        self.buf.clear()
        return out

    def expect_eof(self) -> None:
        rest = self.read_to_eof()
        assert rest == b"", f"expected EOF, got {rest!r}"

    def expect_silence(self, seconds: float = 0.2) -> None:
        """Nothing arrives, and the server does not close, for `seconds`."""
        assert not self.buf, f"unexpected data {bytes(self.buf)!r}"
        ready, _, _ = select.select([self.sock], [], [], seconds)
        if ready:
            self.sock.settimeout(1.0)
            data = self.sock.recv(65536)
            raise AssertionError(f"expected silence, got {data!r}" if data else "server closed")

    # ---- commands --------------------------------------------------------

    def push(self, payload: bytes) -> bytes:
        self.send(b"PUSH %d\r\n" % len(payload) + payload + CRLF)
        return self.recv_line()

    def pop(self) -> bytes | None:
        """POP. Returns the payload, or None if the queue was empty."""
        self.send(b"POP\r\n")
        return self._read_message(allow_empty=True)

    def bpop_send(self) -> None:
        self.send(b"BPOP\r\n")

    def read_message(self) -> bytes:
        msg = self._read_message(allow_empty=False)
        assert msg is not None
        return msg

    def _read_message(self, allow_empty: bool) -> bytes | None:
        line = self.recv_line()
        if allow_empty and line == b"EMPTY\r\n":
            return None
        assert line.startswith(b"MSG "), f"expected MSG, got {line!r}"
        n = int(line[4:-2])
        payload = self.recv_exact(n)
        self.expect(CRLF)
        return payload


def message(payload: bytes) -> bytes:
    """The bytes of a `MSG` reply carrying payload."""
    return b"MSG %d\r\n" % len(payload) + payload + CRLF


def push_cmd(payload: bytes) -> bytes:
    """The bytes of a `PUSH` command carrying payload."""
    return b"PUSH %d\r\n" % len(payload) + payload + CRLF
