#!/usr/bin/env python3
"""Real PTY tests for the new serial API; no network or serial hardware."""
import ctypes as C
import os
import pty
import select
import termios
import threading
import time

from test_transport import (lib, prototype, CALLBACK, KEY, crypt, encrypt, decrypt,
                            answer, connect, destroy, disconnect, fd, send,
                            receive, exchange, error, Options, init)


class SerialOptions(C.Structure):
    _fields_ = [("struct_size", C.c_size_t), ("transport", C.c_int),
                ("device", C.c_char_p), ("master_key", C.c_char_p),
                ("baud", C.c_int), ("data_bits", C.c_int),
                ("stop_bits", C.c_int), ("parity", C.c_char),
                ("timeout_seconds", C.c_int), ("cancelled", CALLBACK),
                ("userdata", C.c_void_p)]


serial_init = prototype(lib, "aid_client_serial_options_init", None, C.POINTER(SerialOptions))
serial_create = prototype(lib, "aid_client_create_serial", C.c_void_p, C.POINTER(SerialOptions))


def options(device, encrypted):
    config = SerialOptions()
    serial_init(C.byref(config))
    assert config.struct_size == C.sizeof(config)
    assert (config.transport, config.baud, config.data_bits,
            config.stop_bits, config.parity) == (4, 115200, 8, 1, b"N")
    config.device = device
    config.transport = 4 if encrypted else 3
    config.master_key = KEY if encrypted else None
    config.timeout_seconds = 2
    return config


def check_serial(encrypted):
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    config = options(os.ttyname(slave).encode(), encrypted)
    client = serial_create(C.byref(config))
    assert client
    stop = threading.Event()
    seen = []
    errors = []

    def peer():
        pending = b""
        try:
            while not stop.is_set():
                if not select.select([master], [], [], .05)[0]:
                    continue
                pending += os.read(master, 65536)
                while b"\n" in pending:
                    line, pending = pending.split(b"\n", 1)
                    seen.append(line)
                    request = crypt(decrypt, line) if encrypted else line
                    if request == b"drop":
                        continue
                    if request == b"bad":
                        os.write(master, b"invalid AID1\n" if encrypted else b"invalid\x00data\n")
                        continue
                    response = b"echo:" + request + b"\nsecond line"
                    wire = (crypt(encrypt, response) if encrypted else response) + b"\n"
                    if request == b"no-terminator":
                        os.write(master, wire[:-1])
                        continue
                    if request == b"extra":
                        os.write(master, wire + b"extra\n")
                        continue
                    os.write(master, wire[:3])
                    time.sleep(.4 if encrypted else .1)
                    os.write(master, wire[3:])
        except Exception as exc:
            errors.append(exc)

    worker = threading.Thread(target=peer, daemon=True)
    try:
        assert connect(client) == 0, error(client)
        assert not os.get_inheritable(fd(client))
        actual = termios.tcgetattr(slave)
        assert not actual[3] & (termios.ICANON | termios.ECHO)
        assert actual[4] == termios.B115200
        duplicate = serial_create(C.byref(config))
        try:
            assert duplicate and connect(duplicate) < 0, "serial line shared by two handles"
        finally:
            destroy(duplicate)
        worker.start()
        assert send(client, b"") < 0
        assert send(client, b"bad\nrequest") < 0
        assert send(client, b"x" * (1024 * 1024 + 1)) < 0
        expected = b"echo:hello\nsecond line" + (b"" if encrypted else b"\n")
        assert answer(exchange(client, b"hello")) == expected
        assert seen[0].startswith(b"AID1:") if encrypted else seen[0] == b"hello"
        assert answer(exchange(client, b"hello")) == expected
        if encrypted:
            assert seen[0] != seen[1], "encryption reused wire ciphertext"
        assert not exchange(client, b"bad")
        assert (b"AID1" if encrypted else b"NUL") in error(client)
        disconnect(client)
        assert termios.tcgetattr(slave) == original
        assert connect(client) == 0
        assert not exchange(client, b"no-terminator")
        assert (b"Timed out" if encrypted else b"Incomplete") in error(client)
        disconnect(client)
        assert connect(client) == 0
        if encrypted:
            assert not exchange(client, b"extra") and b"extra data" in error(client)
        assert not exchange(client, b"drop") and b"Timed out" in error(client)
        assert not errors, errors
    finally:
        stop.set()
        if worker.is_alive():
            worker.join(2)
        destroy(client)
        os.close(master)
        os.close(slave)


def check_blocked_send():
    master, slave = pty.openpty()
    config = options(os.ttyname(slave).encode(), False)
    config.timeout_seconds = 1
    cancelled = threading.Event()
    callback = CALLBACK(lambda _: int(cancelled.is_set()))
    config.cancelled = callback
    client = serial_create(C.byref(config))
    try:
        assert client and connect(client) == 0
        before = time.monotonic()
        assert send(client, b"x" * (1024 * 1024)) < 0 and b"Timed out" in error(client)
        assert time.monotonic() - before < 3
        timer = threading.Timer(.2, cancelled.set)
        timer.start()
        try:
            assert send(client, b"x" * (1024 * 1024)) < 0 and b"cancelled" in error(client)
        finally:
            timer.join()
        cancelled.clear()
        timer = threading.Timer(.2, cancelled.set)
        timer.start()
        try:
            assert not receive(client) and b"cancelled" in error(client)
        finally:
            timer.join()
        cancelled.clear()
        os.close(master)
        master = -1
        assert not receive(client) and b"disconnected" in error(client)
    finally:
        destroy(client)
        if master >= 0:
            os.close(master)
        os.close(slave)


def main():
    # Original initializer must never write beyond the 0.1.0 structure.
    class Guard(C.Structure):
        _fields_ = [("old_options", Options), ("canary", C.c_uint64)]
    guard = Guard()
    guard.canary = 0x123456789abcdef0
    init(C.byref(guard.old_options))
    assert guard.canary == 0x123456789abcdef0
    assert not serial_create(None)
    config = options(b"/dev/null", True)
    config.master_key = None
    assert not serial_create(C.byref(config))
    config = options(b"/dev/null", False)
    config.baud = 12345
    assert not serial_create(C.byref(config))
    config.baud = 9600
    config.parity = b"X"
    assert not serial_create(C.byref(config))
    config.parity = b"N"
    client = serial_create(C.byref(config))
    assert client
    try:
        assert connect(client) < 0
    finally:
        destroy(client)
    check_serial(False)
    check_serial(True)
    check_blocked_send()
    print("libaidclient serial PTY: plaintext/AID1 framing, split and incomplete replies, exclusive advisory lock, termios restoration, size limits, timeout, cancellation and disconnect: PASS")


if __name__ == "__main__":
    main()
