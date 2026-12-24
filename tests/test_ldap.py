#!/usr/bin/env python3
"""Exercise libldap against a small TLS LDAP protocol fixture (not slapd)."""
import contextlib
import ctypes
import os
from pathlib import Path
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time

DAEMON = Path(sys.argv[1]).resolve()
CRYPTO = ctypes.CDLL(str(Path(sys.argv[2]).resolve()))
LIBC = ctypes.CDLL(None)
LIBC.free.argtypes = [ctypes.c_void_p]
for name in ("aid_transport_encrypt", "aid_transport_decrypt"):
    function = getattr(CRYPTO, name)
    function.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    function.restype = ctypes.c_void_p
KEY = b"ldap-test-transport-key"
BASE = b"dc=example,dc=org"
LOOKUP = b"cn=lookup," + BASE
GROUP = b"cn=aid-admins,ou=groups," + BASE
USER_BASE = b"ou=users," + BASE
GROUP_BASE = b"ou=groups," + BASE
ERRORS = []
SLOW = threading.Event()
RELEASE = threading.Event()
BINDS = []
MODE = "normal"


def tlv(tag, value):
    size = len(value)
    length = bytes([size]) if size < 128 else b"\x82" + size.to_bytes(2, "big")
    return bytes([tag]) + length + value


def unpack(data):
    tag, length = data[:2]
    offset = 2
    if length & 128:
        count = length & 127
        length = int.from_bytes(data[offset:offset+count], "big")
        offset += count
    return tag, data[offset:offset+length], data[offset+length:]


def recv_exact(sock, count):
    result = b""
    while len(result) < count:
        block = sock.recv(count-len(result))
        if not block:
            if not result:
                return b""
            raise EOFError("incomplete LDAP message")
        result += block
    return result


def read_message(sock):
    header = recv_exact(sock, 2)
    if not header:
        return None
    assert header[0] == 0x30
    length = header[1]
    if length & 128:
        length = int.from_bytes(recv_exact(sock, length & 127), "big")
    data = recv_exact(sock, length)
    tag, identifier, data = unpack(data)
    assert tag == 2
    operation, body, _ = unpack(data)
    return identifier, operation, body


def send(sock, identifier, operation, value):
    sock.sendall(tlv(0x30, tlv(2, identifier) + tlv(operation, value)))


def result(sock, identifier, operation, code=0):
    send(sock, identifier, operation, tlv(10, bytes([code])) + tlv(4, b"") + tlv(4, b""))


def user_dn(username):
    return b"uid=" + username + b"," + USER_BASE


class Directory(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        try:
            if self.server.starttls:
                identifier, operation, body = read_message(sock)
                assert operation == 0x77 and b"1.3.6.1.4.1.1466.20037" in body
                result(sock, identifier, 0x78)
            try:
                sock = self.server.tls.wrap_socket(sock, server_side=True)
            except ssl.SSLError:
                return  # an untrusted certificate must cause handshake failure
            bound = None
            while True:
                message = read_message(sock)
                if message is None:
                    break
                identifier, operation, body = message
                if operation == 0x60:
                    tag, version, fields = unpack(body)
                    assert tag == 2 and version == b"\x03"
                    tag, dn, fields = unpack(fields)
                    assert tag == 4
                    tag, password, _ = unpack(fields)
                    assert tag == 0x80
                    BINDS.append(dn)
                    if dn == user_dn(b"slow"):
                        SLOW.set()
                        assert RELEASE.wait(10)
                    valid = ((dn == LOOKUP and password == b"lookup-secret") or
                             (dn in [user_dn(name) for name in (b"alice", b"bob", b"slow")]
                              and password == b"correct horse"))
                    bound = dn if valid else None
                    result(sock, identifier, 0x61, 0 if valid else 49)
                elif operation == 0x63:
                    assert bound == LOOKUP
                    tag, base, fields = unpack(body)
                    _, scope, fields = unpack(fields)
                    assert scope == (b"\x01" if base == USER_BASE else b"\x02")
                    for _ in range(4):
                        _, _, fields = unpack(fields)
                    filter_tag, comparison, fields = unpack(fields)
                    assert filter_tag == 0xa3  # equality, not wildcard/injection
                    _, attribute, comparison = unpack(comparison)
                    _, value, _ = unpack(comparison)
                    entries = []
                    if MODE == "user-search-error" and base == USER_BASE:
                        result(sock, identifier, 0x65, 32)
                        continue
                    if base == USER_BASE:
                        assert attribute == b"uid"
                        if value in (b"alice", b"bob", b"slow"):
                            entries = [user_dn(value)]
                        if value == b"duplicate":
                            entries = [user_dn(b"duplicate"), user_dn(b"duplicate2")]
                    else:
                        assert base == GROUP_BASE and attribute == b"cn" and value == b"aid-admins"
                        entries = [GROUP] if MODE != "duplicate-group" else [GROUP, b"cn=aid-admins,ou=other," + GROUP_BASE]
                    for entry in entries:
                        send(sock, identifier, 0x64, tlv(4, entry) + tlv(0x30, b""))
                    result(sock, identifier, 0x65)
                elif operation == 0x6e:
                    assert bound == LOOKUP
                    _, dn, fields = unpack(body)
                    _, attr_value, _ = unpack(fields)
                    _, attribute, attr_value = unpack(attr_value)
                    _, member, _ = unpack(attr_value)
                    assert dn == GROUP and attribute == b"member"
                    result(sock, identifier, 0x6f, 6 if member in
                           (user_dn(b"alice"), user_dn(b"slow")) else 5)
                elif operation == 0x42:
                    break
                else:
                    raise AssertionError(operation)
        except (ConnectionResetError, BrokenPipeError, ssl.SSLEOFError):
            pass
        except Exception as error:
            ERRORS.append(repr(error))
        finally:
            sock.close()


class LDAPServer(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


@contextlib.contextmanager
def daemon(root, directory, trusted=True, legacy=True, debug=False, expected_log=None):
    port, plain = free_port(), free_port()
    while plain == port:
        plain = free_port()
    config = root / "aid.conf"
    password_hash = subprocess.check_output([str(DAEMON.with_name("aid-keygen")),
                                            "--enable-password", "local-password"]).decode().strip()
    config.write_text("""foreground=true
debug={}
provider=gemini
api_key=fixture
provider_base_url=http://127.0.0.1:1/v1beta
ai_retry_enabled=false
master_key={}
enable_password_hash={}
[ldap]
enabled=true
server_uri={}://127.0.0.1:{}
base_dn=dc=example,dc=org
user_ou=ou=users
group_ou=ou=groups
user_scope=one
group_scope=sub
required_group=aid-admins
lookup_bind_dn=cn=lookup,dc=example,dc=org
lookup_password=lookup-secret
ca_file={}
timeout_seconds=3
allow_legacy_encrypted={}
[listener:encrypted]
type=udp
bind=127.0.0.1
port={}
encryption=true
[listener:plain]
type=udp
bind=127.0.0.1
port={}
encryption=false
""".format("true" if debug else "false", KEY.decode(), password_hash, "ldap" if directory.starttls else "ldaps",
           directory.server_address[1], root / ("cert.pem" if trusted else "wrong.pem"),
           "true" if legacy else "false", port, plain))
    environment = {k: v for k, v in os.environ.items() if not k.startswith("AID_")}
    log = root / "daemon.log"
    with log.open("w") as output:
        process = subprocess.Popen([str(DAEMON), "-c", str(config)], stdout=output,
                                   stderr=output, env=environment)
        try:
            deadline = time.monotonic() + 5
            while "session manager ready" not in log.read_text():
                assert process.poll() is None and time.monotonic() < deadline, log.read_text()
                time.sleep(.05)
            yield port, plain
        finally:
            process.terminate()
            process.wait(timeout=20)
            contents = log.read_text()
            if sys.exc_info()[0] or process.returncode:
                print(contents)
            assert process.returncode == 0
            assert "[REQ]" not in contents, contents
            assert "correct horse" not in contents and "lookup-secret" not in contents
            assert "authentication worker stopped" in contents
            if expected_log:
                assert expected_log in contents, contents


def crypt(name, value):
    pointer = getattr(CRYPTO, name)(value, KEY)
    assert pointer
    try:
        return ctypes.string_at(pointer)
    finally:
        LIBC.free(pointer)


class Client:
    def __init__(self, port, encrypted=True):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(8)
        self.sock.connect(("127.0.0.1", port))
        self.encrypted = encrypted

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.sock.close()

    def send(self, text):
        data = text.encode()
        self.sock.send(crypt("aid_transport_encrypt", data) if self.encrypted else data)

    def receive(self):
        data = self.sock.recv(65535)
        return (crypt("aid_transport_decrypt", data) if self.encrypted else data).decode()

    def request(self, text, expected):
        self.send(text)
        response = self.receive()
        assert expected in response, (text.split(" ")[0], expected, response)

    def begin(self, username):
        self.request("/enable", "Username:")
        self.request("/auth username " + username, "Password:")

    def login(self, username, password, expected):
        self.begin(username)
        self.request("/auth password " + password, expected)


def certificate(root, name):
    config = root / (name + ".conf")
    config.write_text("[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n"
                      "[dn]\nCN=127.0.0.1\n[ext]\nsubjectAltName=IP:127.0.0.1\n"
                      "basicConstraints=critical,CA:TRUE\n")
    subprocess.check_call(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                           "-days", "1", "-config", str(config),
                           "-keyout", str(root / (name + ".key")),
                           "-out", str(root / (name + ".pem"))],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    global MODE
    with tempfile.TemporaryDirectory(prefix="aid-ldap-test-") as temp:
        root = Path(temp)
        certificate(root, "cert")
        certificate(root, "wrong")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(str(root / "cert.pem"), str(root / "cert.key"))
        with LDAPServer(("127.0.0.1", 0), Directory) as directory:
            directory.tls = tls
            directory.starttls = False
            threading.Thread(target=directory.serve_forever, daemon=True).start()
            try:
                with daemon(root, directory, debug=True,
                            expected_log="stage=user search failed: No such object (ldap_status=32)") as (port, plain), Client(port) as user, \
                     Client(port) as other, Client(plain, False) as plaintext:
                    plaintext.request("/enable", "requires a local UNIX")
                    plaintext.request("/enable local-password", "LDAP requires")
                    user.request(" /enable local-password ", "LDAP requires")
                    user.request("/auth password ignored", "No authentication")
                    user.login("alice", "correct horse", "Privileged mode enabled")
                    user.request("/log status", "Logging level: DEBUG")
                    user.request("/log level warn", "AID#")
                    user.request("/log level default", "AID#")
                    user.request("/log status", "Logging level: DEBUG")
                    user.request("/log level debug", "AID#")
                    other.request("/log level debug", "Insufficient privilege")
                    user.request("/disable", "AID>")
                    user.login("alice", "wrong", "authentication failed")
                    user.login("bob", "correct horse", "authentication failed")
                    user.login("duplicate", "correct horse", "authentication failed")
                    user.login("*)(uid=*)", "correct horse", "authentication failed")
                    MODE = "user-search-error"
                    user.login("alice", "correct horse", "authentication failed")
                    MODE = "duplicate-group"
                    user.login("alice", "correct horse", "authentication failed")
                    MODE = "normal"
                    user.begin("slow")
                    user.send("/auth password correct horse")
                    assert SLOW.wait(3)
                    other.request("/status", "AID")
                    other.begin("alice")
                    other.request("/auth password correct horse", "worker busy")
                    user.request("/auth cancel", "AID>")
                    RELEASE.set()
                    time.sleep(1)
                    user.request("/log level debug", "Insufficient privilege")
                    user.request("/auth password ignored", "No authentication")
                before = len(BINDS)
                with daemon(root, directory, trusted=False,
                            expected_log="[WARN ] [LDAP] stage=") as (port, _), Client(port) as user:
                    user.request("/log status", "Logging level: INFO")
                    user.login("alice", "correct horse", "authentication failed")
                assert len(BINDS) == before
                with daemon(root, directory, legacy=False) as (port, _), Client(port) as user:
                    user.request("/enable", "requires a local UNIX")
                # Switch listener behavior only between daemon instances.
                directory.starttls = True
                with daemon(root, directory) as (port, _), Client(port) as user:
                    user.login("alice", "correct horse", "Privileged mode enabled")
                assert not ERRORS, ERRORS
                print("LDAP TLS/StartTLS, verified CA, bind, unique user/group, direct membership, injection, cancellation, busy worker, privilege, credential isolation, startup debug level, reset and error logging: PASS")
            finally:
                RELEASE.set()
                directory.shutdown()


if __name__ == "__main__":
    main()
