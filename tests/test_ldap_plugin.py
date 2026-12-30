#!/usr/bin/env python3
"""LDAP admin plugin: real libldap with disposable loopback TLS BER fixtures."""
import concurrent.futures
import json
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
WRITER = b"CN=aid-writer," + BASE
SCHEMA_WRITER = b"CN=aid-schema-writer," + BASE
OPEN_SCHEMA_BASE = b"cn=schema,cn=config"
WRITE_BASE = b"OU=Sandbox," + BASE
WRITES = []
GROUP = b"CN=aid-admins,OU=Groups," + BASE
TRANSPORT_KEY = b"fixture"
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
                    bound = ((dn == LOOKUP and password == b"fixture-password") or
                             (dn == ENTRY and password == b"user-password") or
                             (dn == WRITER and password == b"write-fixture-password") or
                             (dn == SCHEMA_WRITER and password == b"schema-fixture-password"))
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
                    elif base == OPEN_SCHEMA_BASE:
                        assert dn == SCHEMA_WRITER and scope == b"\x00"
                        entry(sock, identifier, OPEN_SCHEMA_BASE, {b"objectClass": [b"olcSchemaConfig"]})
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
                    elif base == b"OU=Users," + BASE:
                        assert scope in (b"\x01", b"\x02")
                        entry(sock, identifier, ENTRY, {})
                    elif base == BASE:
                        assert scope in (b"\x01", b"\x02")
                        entry(sock, identifier, GROUP if b"aid-admins" in filter_value else ENTRY, {})
                        if b"many" in filter_value:
                            result(sock, identifier, 0x65, 4)
                            continue
                    else:
                        result(sock, identifier, 0x65, 32)
                        continue
                    result(sock, identifier, 0x65)
                elif operation in (0x68, 0x66):
                    assert bound and dn in (WRITER, SCHEMA_WRITER)
                    _, target_dn, fields = unpack(body)
                    tag, modifications, remaining = unpack(fields)
                    assert tag == 0x30 and not remaining
                    changes = {}
                    while modifications:
                        tag, attribute_fields, modifications = unpack(modifications)
                        assert tag == 0x30
                        if operation == 0x66:
                            tag, change_kind, attribute_fields = unpack(attribute_fields)
                            assert tag == 10 and change_kind == b"\x02"
                            tag, attribute_fields, remaining = unpack(attribute_fields)
                            assert tag == 0x30 and not remaining
                        tag, attribute, attribute_fields = unpack(attribute_fields)
                        assert tag == 4
                        tag, values, remaining = unpack(attribute_fields)
                        assert tag == 0x31 and not remaining
                        decoded = []
                        while values:
                            tag, value, values = unpack(values)
                            assert tag == 4
                            decoded.append(value)
                        changes[attribute] = decoded
                    if dn == SCHEMA_WRITER:
                        assert operation == 0x68
                        assert target_dn.lower().endswith(b"," + (AD_SCHEMA if self.server.active_directory else OPEN_SCHEMA_BASE).lower())
                    else:
                        assert target_dn.endswith(b"," + WRITE_BASE)
                    with LOCK:
                        WRITES.append((operation, target_dn, changes))
                    result(sock, identifier, 0x69 if operation == 0x68 else 0x67,
                           50 if target_dn.startswith(b"CN=Denied,") else 0)
                elif operation in (0x4a, 0x6c):
                    assert bound and dn == WRITER
                    changes = {}
                    if operation == 0x4a:
                        target_dn = body
                    else:
                        _, target_dn, fields = unpack(body)
                        _, new_rdn, fields = unpack(fields)
                        tag, delete_old, remaining = unpack(fields)
                        assert tag == 1 and delete_old != b"\x00" and not remaining
                        changes = {b"new_rdn": [new_rdn]}
                    assert target_dn.endswith(b"," + WRITE_BASE)
                    with LOCK:
                        WRITES.append((operation, target_dn, changes))
                    result(sock, identifier, 0x6b if operation == 0x4a else 0x6d)
                elif operation == 0x6e:
                    assert bound
                    _, group_dn, fields = unpack(body)
                    _, attribute_value, _ = unpack(fields)
                    _, attribute, attribute_value = unpack(attribute_value)
                    _, member, _ = unpack(attribute_value)
                    result(sock, identifier, 0x6f, 6 if
                           group_dn == GROUP and attribute == b"member" and member == ENTRY else 5)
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


def invoke(descriptor, state, command, privileged=True, capacity=8193, operation=0, session=1, generation=1):
    raw = command.encode()
    output = C.create_string_buffer(capacity)
    io = PluginIO(C.sizeof(PluginIO), session, int(privileged),
                  (b"/ldap", b"/ldap_read", b"/ldap_write")[operation], raw, len(raw),
                  output, capacity, 0, generation)
    code = descriptor.operations[operation].execute(state, C.byref(io))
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


def free_udp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(("127.0.0.1", 0))
        return reservation.getsockname()[1]


class Aid1:
    def __init__(self, library_path):
        self.library = C.CDLL(str(library_path))
        self.libc = C.CDLL(None)
        self.libc.free.argtypes = [C.c_void_p]
        for name in ("aid_transport_encrypt", "aid_transport_decrypt"):
            function = getattr(self.library, name)
            function.argtypes = [C.c_char_p, C.c_char_p]
            function.restype = C.c_void_p

    def apply(self, name, value):
        pointer = getattr(self.library, name)(value, TRANSPORT_KEY)
        assert pointer, "AID1 conversion failed"
        try:
            return C.string_at(pointer)
        finally:
            self.libc.free(pointer)


def test_daemon(root, daemon, module_path, server, plugin_config, crypto,
                system_mode=False, allow_udp=False, auth_legacy=False, with_write=False):
    plugin_dir = root / "plugins"
    plugin_dir.mkdir(mode=0o700, exist_ok=True)
    shutil.copyfile(str(module_path), str(plugin_dir / "ldap.so"))
    port, encrypted_port = free_udp_port(), free_udp_port()
    while encrypted_port == port:
        encrypted_port = free_udp_port()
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
[listener:encrypted]
type=udp
bind=127.0.0.1
port={}
encryption=true
""".format(password_hash, plugin_dir, (
        "[ldap]\nenabled=true\nserver_uri=ldap://127.0.0.1:{}/\nbase_dn={}\n"
        "lookup_bind_dn={}\nlookup_password=fixture-password\n"
        "ca_file={}\nrequired_group=aid-admins\nusername_attribute=uid\n"
        "user_scope=sub\ngroup_scope=sub\ntimeout_seconds=3\nallow_legacy_encrypted={}\n"
    ).format(server.server_address[1], BASE.decode(), LOOKUP.decode(), root / "cert.pem",
             "true" if auth_legacy else "false")
        if system_mode else "", port, encrypted_port)
    if unix:
        configuration += "[listener:unix]\ntype=unix\npath={}\nencryption=false\n".format(sock_path)
    config = root / "aid.conf"
    config.write_text(configuration)
    # Exercise omission (default off) as well as explicit opt-in.
    plugin_text = "USE_SYSTEM_LDAP=Yes\n" if system_mode else independent_config(root, server)
    if allow_udp:
        plugin_text += "ALLOW_ENCRYPTED_UDP=Yes\n"
    if with_write:
        plugin_text += ("ALLOW_WRITE=Yes\nwrite_base_dn={}\nwrite_bind_dn={}\n"
                        "write_password=write-fixture-password\n").format(WRITE_BASE.decode(), WRITER.decode())
    plugin_config.write_text(plugin_text)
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
            assert ("WARNING: legacy AID1" in logs) == allow_udp
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                client.bind(("127.0.0.1", 0))
                source_port = client.getsockname()[1]
                client.settimeout(5)
                client.connect(("127.0.0.1", port))

                def udp(message, expected, encrypted=False):
                    data = message.encode()
                    if encrypted:
                        data = crypto.apply("aid_transport_encrypt", data)
                    client.send(data)
                    response = client.recv(65535)
                    if encrypted:
                        assert response.startswith(b"AID1:") and ENTRY not in response
                        response = crypto.apply("aid_transport_decrypt", response)
                    response = response.decode()
                    assert expected in response, (message, response)
                    return response

                udp("/plugins", "ldap")
                assert "/ldap " not in udp("/help", "PLUGIN COMMANDS")
                udp("/ldap status", "Insufficient privilege")
                if not system_mode:
                    udp("/enable local-password", "Privileged mode enabled")
                    udp("/help", "/ldap")
                    udp("/ldap_write status", "local UNIX socket")
                    udp("/ldap_write add " + WRITE_BASE.decode(), "local UNIX socket")
                    before = len(QUERIES)
                    udp("/ldap search (cn=Alice)", "explicitly permitted encrypted UDP")
                    assert len(QUERIES) == before
                else:
                    udp("/enable", "requires a local UNIX")

                # Same source socket/port, different listener, no inherited
                # privilege across listeners. Plaintext is dropped on the
                # encrypted listener before any plugin query is dispatched.
                client.connect(("127.0.0.1", encrypted_port))
                assert client.getsockname()[1] == source_port
                udp("/ldap status", "Insufficient privilege", True)
                client.settimeout(.35)
                client.send(b"/ldap search (cn=Alice)")
                try:
                    client.recv(65535)
                    raise AssertionError("plaintext accepted on encrypted UDP listener")
                except socket.timeout:
                    pass
                finally:
                    client.settimeout(5)

                if system_mode and auth_legacy:
                    udp("/enable", "Username:", True)
                    udp("/auth username alice", "Password:", True)
                    udp("/auth password user-password", "Privileged mode enabled", True)
                elif not system_mode:
                    udp("/enable local-password", "Privileged mode enabled", True)
                else:
                    udp("/enable", "requires a local UNIX", True)

                if not system_mode or auth_legacy:
                    udp("/help", "/ldap", True)
                    before = len(QUERIES)
                    if allow_udp:
                        udp("/ldap status", "ALLOW_ENCRYPTED_UDP=Yes", True)
                        udp("/ldap_write status", "local UNIX socket", True)
                        udp("/ldap search (cn=Alice)", ENTRY.decode(), True)
                        assert len(QUERIES) > before
                        before = len(QUERIES)
                        udp("/ldap add anything", "explicitly permitted encrypted UDP", True)
                        udp("/ldap schema add test", "explicitly permitted encrypted UDP", True)
                        assert len(QUERIES) == before
                        # The same source address/port switching back to the
                        # plaintext listener must never acquire LDAP access.
                        client.connect(("127.0.0.1", port))
                        if system_mode:
                            udp("/ldap status", "Insufficient privilege")
                        else:
                            udp("/ldap status", "explicitly permitted encrypted UDP")
                        client.connect(("127.0.0.1", encrypted_port))
                        assert client.getsockname()[1] == source_port
                    else:
                        udp("/ldap search (cn=Alice)", "explicitly permitted encrypted UDP", True)
                        assert len(QUERIES) == before
                    udp("/disable", "User mode", True)
                    udp("/ldap status", "Insufficient privilege", True)
                else:
                    udp("/ldap status", "Insufficient privilege", True)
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
                    if with_write:
                        import re
                        target = b"OU=Test," + WRITE_BASE
                        before = len(WRITES)
                        response = request("/ldap_write add " + target.decode() +
                                           " | objectClass=organizationalUnit | ou=Test",
                                           b"NOT applied", b"Cancel: /ldap_write cancel")
                        token = re.search(rb"confirm ([0-9a-f]{32})", response).group(1).decode()
                        assert len(WRITES) == before
                        request("/ldap_write confirm " + token, b"LDAP write succeeded")
                        assert len(WRITES) == before + 1
                        request("/ldap_write confirm " + token, b"no matching pending write")
                        response = request("/ldap_write modify " + target.decode() + " | description=Updated",
                                           b"NOT applied", b"Cancel: /ldap_write cancel")
                        token = re.search(rb"confirm ([0-9a-f]{32})", response).group(1).decode()
                        request("/disable", b"User mode")
                        request("/enable local-password", b"Privileged mode enabled")
                        request("/ldap_write confirm " + token, b"no matching pending write")
                        assert len(WRITES) == before + 1
                    request("/disable", b"User mode")
                    request("/ldap status", b"Insufficient privilege")
            elif not system_mode and not allow_udp:
                print("LDAP plugin UNIX end-to-end: SKIP (AF_UNIX unavailable or explicitly disabled)")
        finally:
            process.terminate()
            process.wait(timeout=10)
    logs = (root / "daemon.log").read_text()
    assert "fixture-password" not in logs and "user-password" not in logs
    assert "write-fixture-password" not in logs
    print("LDAP daemon system={} encrypted UDP opt-in={} auth legacy={}: PASS".format(
        system_mode, allow_udp, auth_legacy))


def main():
    module_path = Path(sys.argv[1]).resolve()
    module = C.CDLL(str(module_path))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.operations[0].flags == 35
    assert descriptor.operation_count == 3 and descriptor.operations[1].flags == 110
    assert descriptor.operations[2].flags == 19
    module.aid_plugin_initialize_with_host.argtypes = [C.POINTER(C.c_void_p), C.POINTER(Host)]
    module.aid_plugin_initialize_with_host.restype = C.c_int
    module.aid_plugin_allow_encrypted_udp.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p]
    module.aid_plugin_allow_encrypted_udp.restype = C.c_int
    module.aid_plugin_allow_ai_read.argtypes = [C.c_void_p, C.c_char_p]
    module.aid_plugin_allow_ai_read.restype = C.c_int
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
                expect(descriptor, state, "status", "ALLOW_ENCRYPTED_UDP=No")
                expect(descriptor, state, "status", "ALLOW_AI_READ=No")
                assert not module.aid_plugin_allow_ai_read(state, b"/ldap_read")
                assert invoke(descriptor, state, '{"action":"rootdse"}', operation=1)[0] != 0
                assert module.aid_plugin_allow_encrypted_udp(state, b"/ldap", b"status") == 0
                assert len(BINDS) == before
                expect(descriptor, state, "rootdse", "schemaNamingContext")
                expect(descriptor, state, "search (cn=Alice)", ENTRY.decode())
                expect(descriptor, state, "tree", ENTRY.decode())
                expect(descriptor, state, "tree OU=Users", ENTRY.decode())
                assert QUERIES[-1][0] == b"OU=Users," + BASE
                output = expect(descriptor, state, "get " + ENTRY.decode(), "Output limit reached")
                assert "\x1b" not in output and "\\1B" in output and "not-for-output" not in output
                expect(descriptor, state, "schema cn", "attributeID: 2.5.4.3")
                expect(descriptor, state, "search (cn=many)", "Partial LDAP results")
                before = len(BINDS)
                expect(descriptor, state, "get CN=outside,DC=other", "within the configured base", -1)
                expect(descriptor, state, "tree OU=Users,DC=other", "within the configured base", -1)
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
            server.starttls = False
            plugin_config.write_text("USE_SYSTEM_LDAP=Yes\nALLOW_ENCRYPTED_UDP=Yes\nALLOW_AI_READ=Yes\n")
            rc, state = module_init(module, host)
            assert rc == 0
            try:
                expect(descriptor, state, "status", "ALLOW_ENCRYPTED_UDP=Yes")
                expect(descriptor, state, "status", "ALLOW_AI_READ=Yes")
                assert module.aid_plugin_allow_ai_read(state, b"/ldap_read") == 1
                assert module.aid_plugin_allow_ai_read(state, b"/ldap") == 0
                assert module.aid_plugin_allow_encrypted_udp(state, b"/ldap_read", None) == 1
                rc, output = invoke(descriptor, state, json.dumps({"action":"search", "dn":"OU=Users", "filter":"(cn=Alice)"}), operation=1)
                assert rc == 0 and ENTRY.decode() in output and QUERIES[-1][0] == b"OU=Users," + BASE
                before = len(BINDS)
                for arguments in ({"action":"modify", "dn":"OU=Users"}, {"action":"get", "dn":"CN=outside,DC=other"},
                                  {"action":"search", "dn":"OU=Users", "filter":"(cn=Alice)", "server":"ldap://other"},
                                  {"action":"rootdse", "dn":"OU=Users"}, {"action":"search", "filter":"(cn=Alice)", "attributes":"*"}):
                    assert invoke(descriptor, state, json.dumps(arguments), operation=1)[0] != 0
                assert invoke(descriptor, state, '{"action":"rootdse"}', operation=1, privileged=False)[0] != 0
                assert len(BINDS) == before
                for command in (b"status", b"search (cn=Alice)", b"schema cn", b"tree"):
                    assert module.aid_plugin_allow_encrypted_udp(state, b"/ldap", command) == 1
                for command in (b"add", b"delete", b"modify", b"schema add", b"schema ADD",
                                b"schema modify example", b"confirm 123"):
                    assert module.aid_plugin_allow_encrypted_udp(state, b"/ldap", command) == 0
                assert module.aid_plugin_allow_encrypted_udp(state, b"/other", b"status") == 0
            finally:
                descriptor.shutdown(state)
            for invalid in ("USE_SYSTEM_LDAP=Yes\nserver_uri=ldap://localhost\n",
                            "ALLOW_ENCRYPTED_UDP=maybe\n",
                            "ALLOW_AI_READ=maybe\n",
                            "ALLOW_AI_READ=Yes\nALLOW_AI_READ=No\n",
                            "ALLOW_ENCRYPTED_UDP=Yes\nALLOW_ENCRYPTED_UDP=No\n",
                            "USE_SYSTEM_LDAP=Yes\nUSE_SYSTEM_LDAP=No\n",
                            "unknown=1\n", "USE_SYSTEM_LDAP=No\n"):
                plugin_config.write_text(invalid)
                assert module_init(module, host)[0] != 0
            # Capture native stderr to verify physical line numbers and that
            # rejected configuration values (including passwords) never leak.
            diagnostic_path = root / "config-diagnostics.log"
            saved_stderr = os.dup(2)
            try:
                with diagnostic_path.open("wb") as diagnostic:
                    os.dup2(diagnostic.fileno(), 2)
                    for content in (
                        "# comment\n\nUSE_SYSTEM_LDAP=Yes\nmax_search_results=125\n",
                        "USE_SYSTEM_LDAP=Yes\n\nALLOW_AI_READ=Yes\nALLOW_AI_READ=No\n",
                        "USE_SYSTEM_LDAP=Yes\nwrite_password=\n",
                        "secret-unknown-option=secret-value\n",
                        "# comment\n\nmissing-separator\n",
                    ):
                        plugin_config.write_text(content)
                        assert module_init(module, host)[0] != 0
            finally:
                os.dup2(saved_stderr, 2)
                os.close(saved_stderr)
            diagnostic = diagnostic_path.read_text()
            assert "line=4: invalid or unsupported value for max_search_results" in diagnostic
            assert "line=4: duplicate option ALLOW_AI_READ" in diagnostic
            assert "line=2: invalid or unsupported value for write_password" in diagnostic
            assert "line=1: unknown option" in diagnostic
            assert "line=3: expected name=value" in diagnostic
            assert "secret-unknown-option" not in diagnostic and "secret-value" not in diagnostic

            plugin_config.write_text(independent_config(root, server))
            plugin_config.chmod(0o644)
            assert module_init(module, host)[0] != 0
            plugin_config.chmod(0o600)
            server.starttls = True
            if len(sys.argv) > 2:
                daemon = Path(sys.argv[2]).resolve()
                crypto = Aid1(Path(sys.argv[3]).resolve())
                test_daemon(root, daemon, module_path, server, plugin_config, crypto)
                test_daemon(root, daemon, module_path, server, plugin_config, crypto, allow_udp=True, with_write=True)
                # The test target also supports a daemon built without LDAP.
                if os.environ.get("AID_TEST_NO_SYSTEM_LDAP") != "1":
                    test_daemon(root, daemon, module_path, server, plugin_config, crypto,
                                system_mode=True, allow_udp=True)
                    test_daemon(root, daemon, module_path, server, plugin_config, crypto,
                                system_mode=True, allow_udp=True, auth_legacy=True)
                    test_daemon(root, daemon, module_path, server, plugin_config, crypto,
                                system_mode=True, auth_legacy=True)
            server.shutdown()
        assert not ERRORS, ERRORS
        print("LDAP plugin system/independent, LDAPS/StartTLS, rejected CA/bind, safe output, schema discovery, bounds, concurrency, transport policies and config rejection: PASS")


if __name__ == "__main__":
    main()
