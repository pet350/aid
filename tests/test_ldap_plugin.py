#!/usr/bin/env python3
"""LDAP admin plugin: real libldap with disposable loopback TLS BER fixtures."""
import concurrent.futures
import ctypes as C
import os
from pathlib import Path
import shutil
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time

from test_weather import Descriptor, PluginIO

BASE = b"DC=example,DC=org"
ENTRY = b"CN=Alice,OU=Users," + BASE
LOOKUP = b"CN=lookup," + BASE
AD_SCHEMA = b"CN=Schema,CN=Configuration," + BASE
OPEN_SCHEMA = b"cn=Subschema"
ERRORS = []
BINDS = []
QUERIES = []
LOCK = threading.Lock()


def tlv(tag, data):
    length = len(data)
    if length < 128:
        size = bytes([length])
    else:
        raw = length.to_bytes((length.bit_length() + 7) // 8, "big")
        size = bytes([128 | len(raw)]) + raw
    return bytes([tag]) + size + data


def unpack(data):
    tag, length = data[:2]
    offset = 2
    if length & 128:
        count = length & 127
        length = int.from_bytes(data[offset:offset + count], "big")
        offset += count
    return tag, data[offset:offset + length], data[offset + length:]


def recv_exact(sock, count):
    data = b""
    while len(data) < count:
        block = sock.recv(count - len(data))
        if not block:
            if data:
                raise EOFError("incomplete message")
            return b""
        data += block
    return data


def read_message(sock):
    header = recv_exact(sock, 2)
    if not header:
        return None
    assert header[0] == 0x30
    length = header[1]
    if length & 128:
        length = int.from_bytes(recv_exact(sock, length & 127), "big")
    tag, identifier, fields = unpack(recv_exact(sock, length))
    assert tag == 2
    operation, body, _ = unpack(fields)
    return identifier, operation, body


def send(sock, identifier, operation, body):
    sock.sendall(tlv(0x30, tlv(2, identifier) + tlv(operation, body)))


def result(sock, identifier, operation, code=0):
    send(sock, identifier, operation, tlv(10, bytes([code])) + tlv(4, b"") + tlv(4, b""))


def entry(sock, identifier, dn, attributes):
    values = b"".join(tlv(0x30, tlv(4, name) + tlv(0x31, b"".join(tlv(4, value) for value in items)))
                      for name, items in attributes.items())
    send(sock, identifier, 0x64, tlv(4, dn) + tlv(0x30, values))


class Directory(socketserver.BaseRequestHandler):
    def handle(self):
        sock = self.request
        try:
            sock.settimeout(5)
            if self.server.starttls:
                identifier, operation, body = read_message(sock)
                assert operation == 0x77 and b"1.3.6.1.4.1.1466.20037" in body
                result(sock, identifier, 0x78)
            try:
                sock = self.server.tls.wrap_socket(sock, server_side=True)
            except ssl.SSLError:
                return
            bound = False
            while True:
                message = read_message(sock)
                if message is None:
                    break
                identifier, operation, body = message
                if operation == 0x60:
                    _, version, fields = unpack(body)
                    _, dn, fields = unpack(fields)
                    tag, password, _ = unpack(fields)
                    assert version == b"\x03" and tag == 0x80
                    with LOCK:
                        BINDS.append((dn, password))
                    bound = dn == LOOKUP and password == b"fixture-password"
                    result(sock, identifier, 0x61, 0 if bound else 49)
                elif operation == 0x63:
                    assert bound
                    _, base, fields = unpack(body)
                    _, scope, fields = unpack(fields)
                    _, _, fields = unpack(fields)   # deref aliases
                    _, size_limit, fields = unpack(fields)
                    _, _, fields = unpack(fields)   # time limit
                    _, _, fields = unpack(fields)   # types only
                    tag, filter_value, fields = unpack(fields)
                    _, attribute_fields, _ = unpack(fields)
                    attributes = []
                    while attribute_fields:
                        _, attribute, attribute_fields = unpack(attribute_fields)
                        attributes.append(attribute)
                    assert b"userPassword" not in attributes and b"*" not in attributes
                    with LOCK:
                        QUERIES.append((base, scope, tag, filter_value, attributes))
                    assert 1 <= int.from_bytes(size_limit, "big") <= 100
                    if base == b"":
                        capability = {b"namingContexts": [BASE], b"supportedLDAPVersion": [b"3"]}
                        if self.server.active_directory:
                            capability[b"schemaNamingContext"] = [AD_SCHEMA]
                        else:
                            capability[b"subschemaSubentry"] = [OPEN_SCHEMA]
                        entry(sock, identifier, b"", capability)
                    elif base == AD_SCHEMA:
                        assert scope == b"\x01"
                        entry(sock, identifier, b"CN=Common-Name," + AD_SCHEMA,
                              {b"lDAPDisplayName": [b"cn"], b"attributeID": [b"2.5.4.3"]})
                    elif base == OPEN_SCHEMA:
                        assert scope == b"\x00"
                        entry(sock, identifier, OPEN_SCHEMA,
                              {b"attributeTypes": [b"( 2.5.4.3 NAME 'cn' )", b"( 2.5.4.4 NAME 'sn' )"]})
                    elif base == ENTRY:
                        assert scope == b"\x00"
                        entry(sock, identifier, ENTRY, {b"cn": [b"Alice"],
                              b"description": [b"unsafe\x1b[31m\n" + b"x" * 12000],
                              b"userPassword": [b"not-for-output"]})
                    elif base == BASE:
                        assert scope in (b"\x01", b"\x02")
                        entry(sock, identifier, ENTRY, {})
                        if b"many" in filter_value:
                            result(sock, identifier, 0x65, 4)
                            continue
                    else:
                        result(sock, identifier, 0x65, 32)
                        continue
                    result(sock, identifier, 0x65)
                elif operation == 0x42:
                    break
                else:
                    raise AssertionError("unexpected LDAP operation {}".format(operation))
        except (ConnectionResetError, BrokenPipeError, ssl.SSLEOFError):
            pass
        except Exception as error:
            with LOCK:
                ERRORS.append(repr(error))
        finally:
            sock.close()


class LDAPServer(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True
    request_queue_size = 32


def certificate(root, name):
    config = root / (name + ".conf")
    config.write_text("[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n"
                      "[dn]\nCN=127.0.0.1\n[ext]\nsubjectAltName=IP:127.0.0.1\n"
                      "basicConstraints=critical,CA:TRUE\n")
    subprocess.check_call(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                           "-days", "1", "-config", str(config), "-keyout", str(root / (name + ".key")),
                           "-out", str(root / (name + ".pem"))],
                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class SystemLDAP(C.Structure):
    _fields_ = [(name, C.c_char_p) for name in
                ("uri", "base", "bind", "password", "ca")] + [
                    ("timeout", C.c_int), ("scope", C.c_int)]


class Host(C.Structure):
    _fields_ = [("struct_size", C.c_uint32), ("system_ldap", C.POINTER(SystemLDAP))]


def module_init(module, host):
    state = C.c_void_p()
    result = module.aid_plugin_initialize_with_host(C.byref(state), C.byref(host))
    return result, state


def invoke(descriptor, state, command, privileged=True, capacity=8193):
    raw = command.encode()
    output = C.create_string_buffer(capacity)
    io = PluginIO(C.sizeof(PluginIO), 1, int(privileged), b"/ldap", raw, len(raw),
                  output, capacity, 0)
    code = descriptor.operations[0].execute(state, C.byref(io))
    assert io.output_length == len(output.value) < capacity
    return code, output.value.decode("ascii")


def expect(descriptor, state, command, expected, code=0):
    result, output = invoke(descriptor, state, command)
    assert result == code and expected in output, (command, result, output[:400])
    return output


def independent_config(root, server, ca="cert", password="fixture-password"):
    scheme = "ldap" if server.starttls else "ldaps"
    return ("USE_SYSTEM_LDAP=No\nserver_uri={}://127.0.0.1:{}/\nbase_dn={}\n"
            "lookup_bind_dn={}\nlookup_password={}\nca_file={}\n"
            "search_scope=sub\ntimeout_seconds=3\nmax_search_results=5\n").format(
                scheme, server.server_address[1], BASE.decode(), LOOKUP.decode(), password,
                root / (ca + ".pem"))


def can_unix():
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM):
            return os.environ.get("AID_TEST_SKIP_UNIX") != "1"
    except OSError:
        return False


def test_daemon(root, daemon, module_path, server, plugin_config, system_mode=False):
    plugin_dir = root / "plugins"
    plugin_dir.mkdir(mode=0o700, exist_ok=True)
    shutil.copyfile(str(module_path), str(plugin_dir / "ldap.so"))
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    password_hash = subprocess.check_output([str(daemon.with_name("aid-keygen")),
                                             "--enable-password", "local-password"]).decode().strip()
    unix = can_unix()
    sock_path = root / "aid.sock"
    configuration = """foreground=true
provider=gemini
api_key=fixture
provider_base_url=http://127.0.0.1:1/v1beta
master_key=fixture
enable_password_hash={}
plugins_enabled=true
plugin_directory={}
{}[listener:udp]
type=udp
bind=127.0.0.1
port={}
encryption=false
""".format(password_hash, plugin_dir, (
        "[ldap]\nenabled=true\nserver_uri=ldap://127.0.0.1:{}/\nbase_dn={}\n"
        "lookup_bind_dn={}\nlookup_password=fixture-password\n"
        "ca_file={}\nrequired_group=aid-admins\nusername_attribute=uid\n"
        "user_scope=sub\ngroup_scope=sub\ntimeout_seconds=3\n"
    ).format(server.server_address[1], BASE.decode(), LOOKUP.decode(), root / "cert.pem")
        if system_mode else "", port)
    if unix:
        configuration += "[listener:unix]\ntype=unix\npath={}\nencryption=false\n".format(sock_path)
    config = root / "aid.conf"
    config.write_text(configuration)
    plugin_config.write_text("USE_SYSTEM_LDAP=Yes\n" if system_mode else independent_config(root, server))
    environment = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
    environment["AID_LDAP_PLUGIN_CONFIG"] = str(plugin_config)
    with open(root / "daemon.log", "w+") as log:
        process = subprocess.Popen([str(daemon), "-c", str(config)],
                                   env=environment, stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 6
            while "session manager ready" not in (root / "daemon.log").read_text():
                assert process.poll() is None and time.monotonic() < deadline, (root / "daemon.log").read_text()
                time.sleep(.05)
            logs = (root / "daemon.log").read_text()
            assert "initialized mode=" + ("system" if system_mode else "independent") in logs, logs
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                client.settimeout(5)
                client.connect(("127.0.0.1", port))
                def udp(message, expected):
                    client.send(message.encode())
                    response = client.recv(65535).decode()
                    assert expected in response, (message, response)
                    return response
                udp("/plugins", "ldap")
                assert "/ldap " not in udp("/help", "PLUGIN COMMANDS")
                udp("/ldap status", "Insufficient privilege")
                if not system_mode:
                    udp("/enable local-password", "Privileged mode enabled")
                    udp("/help", "/ldap")
                    udp("/ldap status", "local UNIX socket")
                    udp("/ldap add anything", "local UNIX socket")
            if unix and not system_mode:
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                    client.settimeout(5)
                    client.connect(str(sock_path))
                    def request(message, expected, final=None):
                        client.sendall((message + "\n").encode())
                        response = b""
                        while expected not in response or (final and final not in response):
                            block = client.recv(8192)
                            assert block
                            response += block
                        return response
                    request("/enable local-password", b"Privileged mode enabled")
                    request("/ldap search (cn=Alice)", ENTRY, b"Entries shown: 1")
                    request("/disable", b"User mode")
                    request("/ldap status", b"Insufficient privilege")
            elif not system_mode:
                print("LDAP plugin UNIX end-to-end: SKIP (AF_UNIX unavailable or explicitly disabled)")
        finally:
            process.terminate()
            process.wait(timeout=10)
    assert "fixture-password" not in (root / "daemon.log").read_text()
    print("LDAP plugin daemon registration, help, privilege and local transport gate: PASS")


def main():
    module_path = Path(sys.argv[1]).resolve()
    module = C.CDLL(str(module_path))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.operations[0].flags == 19
    module.aid_plugin_initialize_with_host.argtypes = [C.POINTER(C.c_void_p), C.POINTER(Host)]
    module.aid_plugin_initialize_with_host.restype = C.c_int
    assert descriptor.initialize(C.byref(C.c_void_p())) != 0
    with tempfile.TemporaryDirectory(prefix="aid-directory-plugin-") as directory:
        root = Path(directory)
        certificate(root, "cert")
        certificate(root, "wrong")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(str(root / "cert.pem"), str(root / "cert.key"))
        plugin_config = root / "ldap.conf"
        plugin_config.touch(mode=0o600)
        os.environ["AID_LDAP_PLUGIN_CONFIG"] = str(plugin_config)
        os.environ.pop("AID_LDAP_PLUGIN_PASSWORD", None)
        unavailable = Host(C.sizeof(Host), None)
        plugin_config.write_text("USE_SYSTEM_LDAP=Yes\n")
        assert module_init(module, unavailable)[0] != 0
        with LDAPServer(("127.0.0.1", 0), Directory) as server:
            server.tls = tls
            server.starttls = False
            server.active_directory = True
            threading.Thread(target=server.serve_forever, daemon=True).start()
            system = SystemLDAP(("ldaps://127.0.0.1:{}".format(server.server_address[1])).encode(),
                                BASE, LOOKUP, b"fixture-password", str(root / "cert.pem").encode(), 3, 2)
            host = Host(C.sizeof(Host), C.pointer(system))
            rc, state = module_init(module, host)
            assert rc == 0
            before = len(BINDS)
            try:
                expect(descriptor, state, "status", "USE_SYSTEM_LDAP=Yes")
                assert len(BINDS) == before
                expect(descriptor, state, "rootdse", "schemaNamingContext")
                expect(descriptor, state, "search (cn=Alice)", ENTRY.decode())
                expect(descriptor, state, "tree", ENTRY.decode())
                output = expect(descriptor, state, "get " + ENTRY.decode(), "Output limit reached")
                assert "\x1b" not in output and "\\1B" in output and "not-for-output" not in output
                expect(descriptor, state, "schema cn", "attributeID: 2.5.4.3")
                expect(descriptor, state, "search (cn=many)", "Partial LDAP results")
                before = len(BINDS)
                expect(descriptor, state, "get CN=outside,DC=other", "within the configured base", -1)
                expect(descriptor, state, "schema *)(cn=*)", "invalid arguments", -1)
                expect(descriptor, state, "add anything", "invalid arguments", -1)
                assert invoke(descriptor, state, "status", privileged=False)[0] != 0
                assert len(BINDS) == before
                with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                    list(pool.map(lambda index: expect(descriptor, state, "search (cn=Alice)", "Alice"), range(24)))
            finally:
                descriptor.shutdown(state)

            server.starttls = True
            server.active_directory = False
            plugin_config.write_text(independent_config(root, server))
            rc, state = module_init(module, unavailable)
            assert rc == 0
            try:
                expect(descriptor, state, "status", "USE_SYSTEM_LDAP=No")
                output = expect(descriptor, state, "schema cn", "NAME 'cn'")
                assert "NAME 'sn'" not in output
            finally:
                descriptor.shutdown(state)
            plugin_config.write_text(independent_config(root, server, ca="wrong"))
            rc, state = module_init(module, unavailable)
            assert rc == 0
            before = len(BINDS)
            try:
                expect(descriptor, state, "search (cn=Alice)", "StartTLS failed", -1)
            finally:
                descriptor.shutdown(state)
            assert len(BINDS) == before
            plugin_config.write_text(independent_config(root, server, password="wrong"))
            rc, state = module_init(module, unavailable)
            assert rc == 0
            try:
                expect(descriptor, state, "rootdse", "Invalid credentials", -1)
            finally:
                descriptor.shutdown(state)
            for invalid in ("USE_SYSTEM_LDAP=Yes\nserver_uri=ldap://localhost\n",
                            "USE_SYSTEM_LDAP=Yes\nUSE_SYSTEM_LDAP=No\n",
                            "unknown=1\n", "USE_SYSTEM_LDAP=No\n"):
                plugin_config.write_text(invalid)
                assert module_init(module, host)[0] != 0
            plugin_config.write_text(independent_config(root, server))
            plugin_config.chmod(0o644)
            assert module_init(module, host)[0] != 0
            plugin_config.chmod(0o600)
            if len(sys.argv) > 2:
                daemon = Path(sys.argv[2]).resolve()
                test_daemon(root, daemon, module_path, server, plugin_config)
                # The test target also supports a daemon built without LDAP.
                if os.environ.get("AID_TEST_NO_SYSTEM_LDAP") != "1":
                    test_daemon(root, daemon, module_path, server, plugin_config, system_mode=True)
            server.shutdown()
        assert not ERRORS, ERRORS
        print("LDAP plugin system/independent, LDAPS/StartTLS, rejected CA/bind, safe output, schema discovery, bounds, concurrency, read-only and config rejection: PASS")


if __name__ == "__main__":
    main()
