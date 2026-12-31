#!/usr/bin/env python3
"""Client integration tests: real UDP/UNIX sockets, AID1 and pseudo-terminal."""
import contextlib
import ctypes
import errno
import signal
import os
from pathlib import Path
import pty
import re
import select
import socket
import socketserver
import subprocess
import sys
import tempfile
import termios
import threading
import time
from types import SimpleNamespace
from unittest.mock import Mock

CLIENT = str(Path(sys.argv[1]).resolve())
CRYPTO = ctypes.CDLL(str(Path(sys.argv[2]).resolve()))
LIBC = ctypes.CDLL(None)
LIBC.free.argtypes = [ctypes.c_void_p]
for function_name in ("aid_transport_encrypt", "aid_transport_decrypt"):
    function = getattr(CRYPTO, function_name)
    function.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    function.restype = ctypes.c_void_p
KEY = b"test-client-shared-key"
PASSWORD = b"fixture password !"
ENV = dict(os.environ)
for key in list(ENV):
    if key.startswith("AID_CLIENT_") or key in ("NO_COLOR", "AID_MASTER_KEY"):
        ENV.pop(key)
ENV["TERM"] = "xterm-256color"
ENV["AID_MASTER_KEY"] = KEY.decode()


def crypt(function_name, value):
    pointer = getattr(CRYPTO, function_name)(value, KEY)
    assert pointer, "Invalid AID1 frame"
    try:
        return ctypes.string_at(pointer)
    finally:
        LIBC.free(pointer)


class Protocol:
    def __init__(self, legacy=False):
        self.stage = "idle"
        self.privileged = False
        self.requests = []
        self.legacy = legacy

    def process(self, request):
        self.requests.append(request)
        if request == b"/disable" or request == b"/auth cancel":
            self.privileged = False
            self.stage = "idle"
            return b"User mode.\nAID>"
        if request == b"/enable":
            if self.privileged:
                return b"Privileged mode already enabled.\nAID#"
            if self.legacy:
                return b"Password required. Use /enable <password>.\n"
            self.stage = "username"
            return b"Username:"
        if request == b"/auth username pete" and self.stage == "username":
            self.stage = "password"
            return b"Password:"
        prefix = b"/enable " if self.legacy else b"/auth password "
        if request.startswith(prefix):
            assert self.legacy or self.stage == "password"
            self.stage = "idle"
            self.privileged = request[len(prefix):] == PASSWORD
            return (b"Privileged mode enabled.\nAID#" if self.privileged
                    else b"% Enable authentication failed.\nAID>")
        if request == b"/help":
            return b"Test help\n" + (b"AID#" if self.privileged else b"AID>")
        return b"Echo: " + request


class UDPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        packet, server_socket = self.request
        if self.server.encrypted:
            packet = crypt("aid_transport_decrypt", packet)
        self.server.peers.append(self.client_address)
        answer = self.server.protocol.process(packet)
        if self.server.encrypted:
            answer = crypt("aid_transport_encrypt", answer)
        server_socket.sendto(answer, self.client_address)


class UnixHandler(socketserver.StreamRequestHandler):
    def handle(self):
        for frame in self.rfile:
            request = frame.rstrip(b"\n")
            reply = self.server.protocol.process(request)
            # Deliberately split a response to exercise stream assembly.
            try:
                self.wfile.write(reply[:3])
                self.wfile.flush()
                self.wfile.write(reply[3:] + b"\n")
                self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                # On /quit, a privileged client sends /disable best-effort
                # and closes the stream without waiting for its reply.
                # Any other unexpected disconnect remains a fixture error.
                if request != b"/disable":
                    raise
                return


def test_shutdown_reply_race():
    # Exercise the exact fixture race even where AF_UNIX is unavailable.
    for error in (BrokenPipeError, ConnectionResetError):
        for fail_on_second_write in (False, True):
            for request in (b"/disable", b"/help"):
                protocol = Protocol()
                protocol.privileged = True
                handler = UnixHandler.__new__(UnixHandler)
                handler.server = SimpleNamespace(protocol=protocol)
                handler.rfile = [request + b"\n"]
                handler.wfile = Mock()
                handler.wfile.write.side_effect = ([None, error()] if fail_on_second_write
                                                   else error())
                if request == b"/disable":
                    handler.handle()
                    assert not protocol.privileged
                    assert protocol.requests == [b"/disable"]
                else:
                    try:
                        handler.handle()
                    except error:
                        pass
                    else:
                        raise AssertionError("Unexpected disconnect was swallowed")
    print("UNIX fixture shutdown reply race: PASS")


@contextlib.contextmanager
def fixture(encrypted=True, unix_path=None, legacy=False):
    server = (socketserver.UnixStreamServer(str(unix_path), UnixHandler) if unix_path
              else socketserver.UDPServer(("127.0.0.1", 0), UDPHandler))
    server.protocol = Protocol(legacy=legacy)
    server.encrypted = encrypted
    server.peers = []
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=4)


class Terminal:
    def __init__(self, arguments, extra_env=None):
        master, slave = pty.openpty()
        self.master = master
        self.slave = slave
        self.original = termios.tcgetattr(slave)
        environment = dict(ENV)
        environment.update(extra_env or {})
        self.process = subprocess.Popen(
            [CLIENT] + arguments, stdin=slave, stdout=slave, stderr=slave, env=environment)
        self.pending = b""
        self.transcript = b""

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        os.close(self.slave)
        os.close(self.master)

    def send(self, data):
        os.write(self.master, data)

    def expect(self, value, timeout=6):
        deadline = time.monotonic() + timeout
        while value not in self.pending:
            remaining = deadline - time.monotonic()
            assert remaining > 0, (value, self.pending[-1500:])
            ready, _, _ = select.select([self.master], [], [], remaining)
            assert ready, (value, self.pending[-1500:])
            try:
                chunk = os.read(self.master, 65536)
            except OSError as error:
                if error.errno == errno.EIO:
                    raise AssertionError("Client exited before expected prompt")
                raise
            assert chunk, "Unexpected EOF"
            self.pending += chunk
            self.transcript += chunk
        end = self.pending.index(value) + len(value)
        self.pending = self.pending[end:]

    def finish(self):
        self.send(b"/quit\r")
        assert self.process.wait(timeout=6) == 0
        assert termios.tcgetattr(self.slave) == self.original, "Terminal settings not restored"
        while select.select([self.master], [], [], 0)[0]:
            self.transcript += os.read(self.master, 65536)
        assert PASSWORD not in self.transcript, "Password appeared in terminal output"
        assert b"discard-me" not in self.transcript, "Cancelled password appeared in terminal output"


def options(server, encrypted=True, allow=True):
    result = ["--host", "127.0.0.1", "--port", str(server.server_address[1]), "--timeout", "3"]
    result.append("--encrypt" if encrypted else "--no-encrypt")
    if encrypted and allow:
        result.append("--allow-legacy-ldap")
    return result


def login(terminal, password, expected):
    terminal.send(b"/enable\r")
    terminal.expect(b"Username: ")
    terminal.send(b"pete\r")
    terminal.expect(b"Password: ")
    terminal.send(password + b"\r")
    terminal.expect(expected)


def main():
    test_shutdown_reply_race()
    with fixture() as server, Terminal(options(server) + ["--no-color"]) as terminal:
        terminal.expect(b"AID> ")
        login(terminal, b"wrong", b"% Enable authentication failed.")
        terminal.expect(b"AID> ")
        # Cancel a partially entered password with Ctrl-C; the session survives.
        terminal.send(b"/enable\r")
        terminal.expect(b"Username: ")
        terminal.send(b"pete\r")
        terminal.expect(b"Password: ")
        terminal.send(b"discard-me\x03")
        terminal.expect(b"User mode.")
        terminal.expect(b"AID> ")
        # Test no-echo backspace handling: erase the extra character.
        login(terminal, PASSWORD + b"x\x7f", b"Privileged mode enabled.")
        terminal.expect(b"AID# ")
        terminal.send(b"/help\r")
        terminal.expect(b"Test help")
        terminal.expect(b"LOCAL TEXT CLIENT COMMANDS")
        terminal.expect(b"/color, /colors")
        terminal.expect(b"/quit, /exit")
        terminal.expect(b"AID# ")
        # The last history item is /help, not a credential frame.
        terminal.send(b"\x1b[A\r")
        terminal.expect(b"Test help")
        terminal.expect(b"LOCAL TEXT CLIENT COMMANDS")
        terminal.expect(b"/color, /colors")
        terminal.expect(b"/quit, /exit")
        terminal.expect(b"AID# ")
        terminal.send(b"helloX\x7f\r")
        terminal.expect(b"Echo: hello")
        terminal.expect(b"AID# ")
        terminal.send(b"  /auth password injected\r")
        terminal.expect(b"raw credential commands are not sent")
        terminal.expect(b"AID# ")
        terminal.finish()
        assert b"/auth password " + PASSWORD in server.protocol.requests
        assert b"/auth password discard-me" not in server.protocol.requests
        assert b"/auth password injected" not in server.protocol.requests
        assert len(set(server.peers)) == 1, "UDP session source port changed"
        assert server.protocol.requests.count(b"/help") == 2
        deadline = time.monotonic() + 2
        while b"/disable" not in server.protocol.requests and time.monotonic() < deadline:
            time.sleep(.02)
        assert b"/disable" in server.protocol.requests

    # No LDAP or local password is accepted over plaintext or non-opted-in AID1.
    for encrypted in (False, True):
        with fixture(encrypted=encrypted) as server, Terminal(options(server, encrypted, allow=False) + ["--no-color"]) as terminal:
            terminal.expect(b"AID> ")
            terminal.send(b"/enable\r")
            terminal.expect(b"User mode.")
            terminal.expect(b"AID> ")
            terminal.finish()
            assert server.protocol.requests == [b"/enable", b"/auth cancel"]

    with fixture(legacy=True) as server, Terminal(options(server) + ["--no-color"]) as terminal:
        terminal.expect(b"AID> ")
        terminal.send(b"/enable\r")
        terminal.expect(b"Password: ")
        terminal.send(PASSWORD + b"\r")
        terminal.expect(b"Privileged mode enabled.")
        terminal.expect(b"AID# ")
        terminal.finish()
        assert b"/enable " + PASSWORD in server.protocol.requests

    unix_tested = False
    try:
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        probe.close()
    except PermissionError:
        print("UNIX socket test: SKIP (execution environment disallows AF_UNIX)")
    else:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "aid.sock"
            with fixture(unix_path=path) as server, Terminal(["--socket", str(path), "--no-color", "--timeout", "3"]) as terminal:
                terminal.expect(b"AID> ")
                login(terminal, PASSWORD, b"Privileged mode enabled.")
                terminal.expect(b"AID# ")
                terminal.finish()
                assert b"/auth password " + PASSWORD in server.protocol.requests
                deadline = time.monotonic() + 2
                while server.protocol.privileged and time.monotonic() < deadline:
                    time.sleep(.02)
                assert b"/disable" in server.protocol.requests
                assert not server.protocol.privileged, "UNIX session did not log out"
        unix_tested = True

    with fixture() as server, Terminal(options(server) + ["--no-color"]) as terminal:
        terminal.expect(b"AID> ")
        terminal.send(b"/enable\r")
        terminal.expect(b"Username: ")
        terminal.send(b"pete\r")
        terminal.expect(b"Password: ")
        terminal.send(b"discard-me")
        terminal.process.send_signal(signal.SIGTERM)
        terminal.process.wait(timeout=6)
        assert termios.tcgetattr(terminal.slave) == terminal.original
        assert not any(request.startswith(b"/auth password ") for request in server.protocol.requests)

    with fixture(encrypted=False) as server, Terminal(options(server, False) + [
            "--prompt-color", "#9F4CED", "--input-color", "yellow",
            "--output-color", "cyan"]) as terminal:
        terminal.expect(b"\x1b[38;2;159;76;237mAID> ")
        terminal.send(b"hi\r")
        terminal.expect(b"\x1b[36mEcho: hi")
        terminal.expect(b"AID> ")
        terminal.send(b"/help\r")
        terminal.expect(b"Test help")
        terminal.expect(b"LOCAL TEXT CLIENT COMMANDS")
        terminal.expect(b"/colors output COLOR")
        terminal.expect(b"/quit, /exit")
        terminal.expect(b"AID> ")
        terminal.send(b"/color --help\r")
        terminal.expect(b"Usage: /colors")
        terminal.expect(b"AID> ")
        terminal.send(b"/colors list\r")
        terminal.expect(b"#RRGGBB")
        terminal.expect(b"AID> ")
        terminal.send(b"/color status\r")
        terminal.expect(b"Color mode: auto")
        terminal.expect(b"AID> ")
        terminal.send(b"/color output bright-green\r")
        terminal.expect(b"AID> ")
        terminal.send(b"hi\r")
        terminal.expect(b"\x1b[92mEcho: hi")
        terminal.expect(b"AID> ")
        terminal.send(b"/colors mode never\r")
        terminal.expect(b"AID> ")
        terminal.finish()
        terminal_help = terminal.transcript
        assert terminal_help.count(b"LOCAL TEXT CLIENT COMMANDS") == 1
        assert server.protocol.requests == [b"hi", b"/help", b"hi"]

    with fixture() as server:
        process = subprocess.run([CLIENT] + options(server), input=b"/enable\n/quit\n",
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=ENV, timeout=8)
        assert process.returncode == 0
        assert b"requires interactive" in process.stderr
        assert b"\x1b[" not in process.stdout
        assert server.protocol.requests == [b"/enable", b"/auth cancel"]

    with fixture(encrypted=False) as server:
        process = subprocess.run([CLIENT] + options(server, False) + ["--output-color", "cyan", "--color", "always"],
                                 input=b"hi\n/quit\n", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 env=dict(ENV, AID_CLIENT_OUTPUT_COLOR="red"), timeout=8)
        assert b"\x1b[36mEcho: hi" in process.stdout  # CLI overrides environment.
    print("AID client: UDP/AID1, LDAP success/failure/cancel, hidden password, terminal restoration, legacy opt-in, history/backspace, configurable colors and combined local/daemon help: PASS")
    if unix_tested:
        print("UNIX socket authentication: PASS")


if __name__ == "__main__":
    main()
