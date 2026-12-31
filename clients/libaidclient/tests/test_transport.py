#!/usr/bin/env python3
"""Test the public shared C API against disposable UDP/UNIX peers."""
import concurrent.futures
import ctypes as C
import errno
import os
from pathlib import Path
import socket
import socketserver
import sys
import tempfile
import threading
import time

lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
crypto = C.CDLL(str(Path(sys.argv[2]).resolve()))
libc = C.CDLL(None)
libc.free.argtypes = [C.c_void_p]
CALLBACK = C.CFUNCTYPE(C.c_int, C.c_void_p)


class Options(C.Structure):
    _fields_ = [("struct_size", C.c_size_t), ("transport", C.c_int),
                ("host", C.c_char_p), ("port", C.c_char_p), ("unix_path", C.c_char_p),
                ("master_key", C.c_char_p), ("timeout_seconds", C.c_int),
                ("cancelled", CALLBACK), ("userdata", C.c_void_p)]


def prototype(library, name, result, *args):
    fn = getattr(library, name)
    fn.restype = result
    fn.argtypes = list(args)
    return fn


init = prototype(lib, "aid_client_options_init", None, C.POINTER(Options))
version = prototype(lib, "aid_client_version", C.c_char_p)
create = prototype(lib, "aid_client_create", C.c_void_p, C.POINTER(Options))
destroy = prototype(lib, "aid_client_destroy", None, C.c_void_p)
connect = prototype(lib, "aid_client_connect", C.c_int, C.c_void_p)
disconnect = prototype(lib, "aid_client_disconnect", None, C.c_void_p)
send = prototype(lib, "aid_client_send", C.c_int, C.c_void_p, C.c_char_p)
receive = prototype(lib, "aid_client_receive", C.c_void_p, C.c_void_p)
exchange = prototype(lib, "aid_client_exchange", C.c_void_p, C.c_void_p, C.c_char_p)
release = prototype(lib, "aid_client_free_response", None, C.c_void_p)
error = prototype(lib, "aid_client_last_error", C.c_char_p, C.c_void_p)
fd = prototype(lib, "aid_client_socket_fd", C.c_int, C.c_void_p)
encrypt = prototype(crypto, "aid_transport_encrypt", C.c_void_p, C.c_char_p, C.c_char_p)
decrypt = prototype(crypto, "aid_transport_decrypt", C.c_void_p, C.c_char_p, C.c_char_p)
KEY = b"fixture-transport-key"


def crypt(function, value):
    ptr = function(value, KEY)
    assert ptr
    try:
        return C.string_at(ptr)
    finally:
        libc.free(ptr)


def answer(ptr):
    assert ptr
    try:
        return C.string_at(ptr)
    finally:
        release(ptr)


class UDP(socketserver.BaseRequestHandler):
    def handle(self):
        packet, sock = self.request
        encrypted = packet.startswith(b"AID1:")
        if encrypted:
            packet = crypt(decrypt, packet)
        self.server.peers.append((packet, self.client_address))
        if packet == b"drop":
            return
        result = b"echo:" + packet
        if packet == b"invalid":
            result = b"not AID1" if encrypted else b"embedded\x00nul"
        elif encrypted:
            result = crypt(encrypt, result)
        sock.sendto(result, self.client_address)


class Unix(socketserver.StreamRequestHandler):
    def handle(self):
        for line in self.rfile:
            self.wfile.write(b"echo:")
            self.wfile.flush()
            time.sleep(0.12)
            self.wfile.write(line)
            self.wfile.flush()


def options(port=None, encrypted=True):
    value = Options()
    init(C.byref(value))
    assert value.struct_size == C.sizeof(Options)
    assert value.transport == 1 and value.timeout_seconds == 60
    value.transport = 1 if encrypted else 0
    value.master_key = KEY if encrypted else None
    value.port = str(port).encode() if port else value.port
    value.timeout_seconds = 1
    return value


def check_udp(server, encrypted):
    config = options(server.server_address[1], encrypted)
    # Verify options are copied instead of borrowed.
    key_buffer = C.create_string_buffer(KEY)
    if encrypted:
        config.master_key = C.cast(key_buffer, C.c_char_p)
    client = create(C.byref(config))
    assert client and fd(client) == -1
    config.port = b"0"
    key_buffer.value = b"changed"
    try:
        assert send(client, b"before") < 0
        assert connect(client) == 0 and fd(client) >= 0
        assert not os.get_inheritable(fd(client))
        assert connect(client) < 0
        assert send(client, b"bad\nrequest") < 0 and b"newline" in error(client)
        assert send(client, b"x" * 65508) < 0 and b"large" in error(client)
        if encrypted:
            assert send(client, b"x" * 32768) < 0
        marker = b"alpha" if encrypted else b"beta"
        assert answer(exchange(client, marker)) == b"echo:" + marker
        assert send(client, marker + b"2") == 0
        assert answer(receive(client)) == b"echo:" + marker + b"2"
        peers = [peer for request, peer in server.peers if request in (marker, marker + b"2")]
        assert len(peers) == 2 and peers[0] == peers[1]
        assert not exchange(client, b"invalid")
        assert (b"AID1" if encrypted else b"NUL") in error(client)
        disconnect(client)
        assert fd(client) == -1 and connect(client) == 0
        assert answer(exchange(client, marker + b"3")) == b"echo:" + marker + b"3"
        assert not error(client)
        before = time.monotonic()
        assert not exchange(client, b"drop") and b"Timed out" in error(client)
        assert 0.8 < time.monotonic() - before < 3
    finally:
        destroy(client)


def check_cancel(server):
    config = options(server.server_address[1], False)
    flag = threading.Event()
    callback = CALLBACK(lambda _: int(flag.is_set()))
    config.cancelled = callback
    config.timeout_seconds = 10
    client = create(C.byref(config))
    assert client and connect(client) == 0
    try:
        timer = threading.Timer(0.2, flag.set)
        timer.start()
        before = time.monotonic()
        try:
            assert not exchange(client, b"drop")
            assert b"cancelled" in error(client)
            assert time.monotonic() - before < 2
        finally:
            timer.join()
    finally:
        destroy(client)


def check_parallel(server):
    def worker(index):
        config = options(server.server_address[1], bool(index % 2))
        config.timeout_seconds = 5
        client = create(C.byref(config))
        assert client and connect(client) == 0
        try:
            for count in range(8):
                data = "thread-{}-{}".format(index, count).encode()
                assert answer(exchange(client, data)) == b"echo:" + data
        finally:
            destroy(client)
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(worker, range(8)))


def check_unix():
    with tempfile.TemporaryDirectory() as folder:
        path = str(Path(folder) / "socket")
        try:
            server = socketserver.UnixStreamServer(path, Unix)
        except OSError as exc:
            if exc.errno in (errno.EPERM, errno.EACCES, errno.EAFNOSUPPORT):
                print("libaidclient UNIX: SKIP (environment denies AF_UNIX)")
                return
            raise
        with server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            config = options()
            config.transport = 2
            config.unix_path = path.encode()
            client = create(C.byref(config))
            try:
                assert client and connect(client) == 0
                assert answer(exchange(client, b"first")) == b"echo:first\n"
                assert answer(exchange(client, b"second")) == b"echo:second\n"
                print("libaidclient UNIX split replies: PASS")
            finally:
                destroy(client)
                server.shutdown()
                thread.join(timeout=3)


def main():
    assert version() == b"0.1.1"
    assert not create(None)
    config = Options()
    init(C.byref(config))
    assert not create(C.byref(config))  # encrypted default requires key
    config.transport = 99
    assert not create(C.byref(config))
    config = options(encrypted=False)
    config.struct_size = 1
    assert not create(C.byref(config))
    config = options(encrypted=False)
    config.timeout_seconds = 0
    assert not create(C.byref(config))
    config = options(encrypted=False)
    config.transport = 2
    config.unix_path = b"x" * 256
    assert not create(C.byref(config))
    release(None)
    destroy(None)
    with socketserver.UDPServer(("127.0.0.1", 0), UDP) as server:
        server.peers = []
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            check_udp(server, True)
            check_udp(server, False)
            check_cancel(server)
            check_parallel(server)
        finally:
            server.shutdown()
            thread.join(timeout=3)
    print("libaidclient options, UDP/AID1, stable peer, limits, malformed replies, timeout, cancellation and concurrent handles: PASS")
    check_unix()


if __name__ == "__main__":
    main()
