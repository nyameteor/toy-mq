"""Fixtures: start a real mq-server on a free port and check how it behaves.

Every server's stderr is collected. When a test ends the fixture stops the
server with SIGTERM, requires exit status 0, and fails the test if the log shows
a sanitizer report, a failed assertion, or an allocation that was not freed.
"""

from __future__ import annotations

import ctypes
import os
import re
import resource
import signal
import subprocess
import threading
import time
from collections.abc import Callable, Iterator
from pathlib import Path

import pytest

from mqclient import Client

ROOT = Path(__file__).resolve().parents[2]
SERVER_BIN = Path(os.environ.get("MQ_SERVER", ROOT / "build" / "debug" / "mq-server"))

BAD_LOG_PATTERNS = (
    "AddressSanitizer",
    "LeakSanitizer",
    "runtime error",
    "Assertion",
    "BUG:",
)

PR_SET_PDEATHSIG = 1


def _child_setup(nofile: int | None) -> Callable[[], None]:
    def setup() -> None:
        # Die with the test process, even if nobody can send the child a signal.
        ctypes.CDLL(None).prctl(PR_SET_PDEATHSIG, signal.SIGKILL)
        if nofile is not None:
            resource.setrlimit(resource.RLIMIT_NOFILE, (nofile, nofile))

    return setup


def can_signal_children() -> bool:
    """Some sandboxes refuse to let a process signal its own children."""
    p = subprocess.Popen(["sleep", "2"])
    try:
        os.kill(p.pid, signal.SIGTERM)
    except PermissionError:
        p.wait()
        return False
    p.wait()
    return True


class Server:
    def __init__(self, args: tuple[str, ...], nofile: int | None, allow_exit: bool) -> None:
        self.args = args
        self.allow_exit = allow_exit
        self.log: list[str] = []
        self.clients: list[Client] = []
        self.port = 0
        self._ready = threading.Event()
        self._lock = threading.Lock()
        cmd = [str(SERVER_BIN), *args]
        if "-p" not in args:
            cmd += ["-p", "0"]
        self.proc = subprocess.Popen(
            cmd,
            stderr=subprocess.PIPE,
            text=True,
            preexec_fn=_child_setup(nofile),  # noqa: PLW1509
        )
        self._reader = threading.Thread(target=self._read_log, daemon=True)
        self._reader.start()

    def _read_log(self) -> None:
        assert self.proc.stderr is not None
        for line in self.proc.stderr:
            with self._lock:
                self.log.append(line.rstrip("\n"))
            m = re.search(r"listening on [\d.]+:(\d+)", line)
            if m:
                self.port = int(m.group(1))
                self._ready.set()
        self._ready.set()  # the process ended without listening

    def wait_ready(self, timeout: float = 10.0) -> None:
        self._ready.wait(timeout)
        assert self.port, f"server did not start: rc={self.proc.poll()} log={self.log_text()}"

    def log_text(self) -> str:
        with self._lock:
            return "\n".join(self.log)

    def client(self, timeout: float = 5.0) -> Client:
        c = Client(self.port, timeout=timeout)
        self.clients.append(c)
        return c

    def settle(self, seconds: float = 0.15) -> None:
        """Give the server time to process what was just sent. Use it where a
        test depends on the order in which the server handles two connections."""
        time.sleep(seconds)

    def alive(self) -> bool:
        return self.proc.poll() is None

    def cpu_seconds(self) -> float:
        """User plus system CPU time the server process has used so far."""
        with open(f"/proc/{self.proc.pid}/stat") as f:
            fields = f.read().rsplit(")", 1)[1].split()
        ticks = int(fields[11]) + int(fields[12])  # utime, stime
        return ticks / os.sysconf("SC_CLK_TCK")

    def send_signal(self, sig: signal.Signals) -> None:
        self.proc.send_signal(sig)

    def wait_exit(self, timeout: float = 10.0) -> int:
        return self.proc.wait(timeout)

    def finish(self, signals_ok: bool) -> None:
        for c in self.clients:
            c.close()
        if self.proc.poll() is None and signals_ok:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                pytest.fail(f"server ignored SIGTERM. log:\n{self.log_text()}")
        if self.proc.poll() is not None:
            self._reader.join(5)
            rc = self.proc.returncode
            if not self.allow_exit:
                assert rc == 0, f"server exited with {rc}. log:\n{self.log_text()}"
        for pattern in BAD_LOG_PATTERNS:
            assert pattern not in self.log_text(), f"{pattern!r} in server log:\n{self.log_text()}"


@pytest.fixture(scope="session")
def signals_ok() -> bool:
    return can_signal_children()


@pytest.fixture
def start_server(signals_ok: bool) -> Iterator[Callable[..., Server]]:
    """start_server(*args, nofile=None, allow_exit=False) starts mq-server with
    those options and a free port."""
    assert SERVER_BIN.exists(), f"{SERVER_BIN} not built. Run `make` first."
    servers: list[Server] = []

    def start(*args: str, nofile: int | None = None, allow_exit: bool = False) -> Server:
        s = Server(args, nofile, allow_exit)
        servers.append(s)
        s.wait_ready()
        return s

    yield start
    errors = []
    for s in servers:
        try:
            s.finish(signals_ok)
        except AssertionError as e:
            errors.append(str(e))
    if errors:
        pytest.fail("\n".join(errors))


@pytest.fixture
def server(start_server: Callable[..., Server]) -> Server:
    """A server with the default configuration."""
    return start_server()


@pytest.fixture
def needs_signals(signals_ok: bool) -> None:
    if not signals_ok:
        pytest.skip("this environment does not allow signalling child processes")
