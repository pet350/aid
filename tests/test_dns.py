#!/usr/bin/env python3
"""DNS wire fixtures, bounded parser/transport, real AID UDP and AI dispatch."""
import concurrent.futures
import ctypes as C
import ipaddress
import json
import os
from pathlib import Path
import shutil
import socket
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO

RECORD_TYPES = {"A": 1, "AAAA": 28, "PTR": 12, "MX": 15, "NS": 2,
                "CNAME": 5, "TXT": 16, "SOA": 6, "SRV": 33, "CAA": 257}
ERRORS = []
QUERIES = []
LOCK = threading.Lock()


def wire_name(name):
    if name == ".":
        return b"\x00"
    return b"".join(bytes([len(label)]) + label.encode("ascii")
                    for label in name.rstrip(".").split(".")) + b"\x00"


def query_fields(packet):
    assert len(packet) >= 17 and packet[2:12] == b"\x01\x00\x00\x01" + b"\x00" * 6
    offset = 12
    labels = []
    while packet[offset]:
        length = packet[offset]
        assert 1 <= length <= 63
        offset += 1
        labels.append(packet[offset:offset + length].decode("ascii"))
        offset += length
    offset += 1
    record_type, record_class = struct.unpack("!HH", packet[offset:])
    assert record_class == 1 and record_type in RECORD_TYPES.values()
    return ".".join(labels), record_type


def record(record_type, data, owner=b"\xc0\x0c", ttl=3600):
    return owner + struct.pack("!HHIH", record_type, 1, ttl, len(data)) + data


def response(query, tcp=False):
    name, record_type = query_fields(query)
    with LOCK:
        QUERIES.append((name, record_type, tcp))
    if name == "timeout.example":
        return None
    status = {"missing.example": 3, "refused.example": 5, "failure.example": 2}.get(name, 0)
    flags = 0x8180 | status
    header = query[:2]
    question = query[12:]
    answers = []
    if name in ("tcp.example", "tcp-oversize.example") and not tcp:
        flags |= 0x0200
    elif status or name == "empty.example":
        pass
    elif name == "badname.example":
        pointer = 12 + len(question)
        answers = [record(1, b"\x01\x02\x03\x04", owner=struct.pack("!H", 0xc000 | pointer))]
    elif name == "badlength.example":
        answers = [record(1, b"\x01\x02\x03\x04")[:-1]]
    elif name == "badtxt.example":
        answers = [record(16, b"\x09bad")]
    elif name == "many.example":
        answers = [record(1, bytes([192, 0, 2, number])) for number in range(1, 41)]
    elif name == "longtxt.example":
        answers = [record(16, (b"\xff" + b"\x1b" * 255) * 10)]
    else:
        data = {
            1: socket.inet_aton("192.0.2.42"),
            28: socket.inet_pton(socket.AF_INET6, "2001:db8::42"),
            12: wire_name("jakku.example"),
            2: wire_name("ns.example"),
            5: wire_name("target.example"),
            15: struct.pack("!H", 10) + wire_name("mail.example"),
            16: b"\x06hello!\x05\x1b[31m",
            6: wire_name("ns.example") + wire_name("hostmaster.example") + struct.pack("!IIIII", 2026122601, 3600, 900, 604800, 300),
            33: struct.pack("!HHH", 0, 100, 389) + wire_name("xen.example"),
            257: b"\x00\x05issue" + b"letsencrypt.org"
        }[record_type]
        if name == "alias.example" and record_type == 1:
            answers.append(record(5, wire_name("target.example")))
            answers.append(record(1, data, owner=wire_name("target.example"), ttl=60))
        else:
            answers.append(record(record_type, data))
    return header + struct.pack("!HHHHH", flags, 1, len(answers), 0, 0) + question + b"".join(answers)


class ThreadedTCP(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True
    request_queue_size = 32


class TCPHandler(socketserver.StreamRequestHandler):
    def handle(self):
        try:
            self.connection.settimeout(2)
            length = struct.unpack("!H", self.rfile.read(2))[0]
            query = self.rfile.read(length)
            name, _ = query_fields(query)
            if name == "tcp-oversize.example":
                self.wfile.write(struct.pack("!H", 20000))
                return
            result = response(query, tcp=True)
            if result:
                # Split the frame to exercise complete stream reads.
                self.wfile.write(struct.pack("!H", len(result)) + result[:9])
                self.wfile.flush()
                self.wfile.write(result[9:])
        except Exception as error:
            ERRORS.append(repr(error))


class UDPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        query, server = self.request
        try:
            result = response(query)
            if result is None:
                return
            if query_fields(query)[0] == "mismatch.example":
                server.sendto(bytes([result[0] ^ 1]) + result[1:], self.client_address)
                replacement = result.replace(b"mismatch", b"notmatch", 1)
                server.sendto(replacement, self.client_address)
            server.sendto(result, self.client_address)
        except Exception as error:
            ERRORS.append(repr(error))


def load_module(path):
    module = C.CDLL(str(Path(path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.name == b"dns"
    assert descriptor.operation_count == 1 and not descriptor.initialize
    operation = descriptor.operations[0]
    assert operation.command == b"/dns" and operation.flags == 13
    assert json.loads(operation.parameters_json)["required"] == ["name"]

    def run(payload, success=True, capacity=8193, session=1):
        if isinstance(payload, dict):
            payload = json.dumps(payload)
        payload = payload.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), session, 0, b"/dns", payload,
                      len(payload), output, capacity, 0)
        result = operation.execute(None, C.byref(io))
        assert io.output_length == len(output.value) < capacity
        answer = output.value.decode("ascii")
        assert (result == 0) == success, (payload[:80], result, answer)
        return answer
    return run


def direct_tests(test_module, production_module):
    run = load_module(test_module)
    assert "Usage:" in run("--help")
    for record_type, expected in [("A", "192.0.2.42"), ("AAAA", "2001:db8::42"),
            ("NS", "ns.example"), ("CNAME", "target.example"), ("MX", "10 mail.example"),
            ("SOA", "ns.example hostmaster.example 2026122601 3600 900 604800 300"),
            ("SRV", "0 100 389 xen.example"), ("CAA", '0 "issue" "letsencrypt.org"'),
            ("TXT", '"hello!" "\\027[31m"')]:
        answer = run(record_type + " fixture.example")
        assert expected in answer and "3600  IN  " + record_type in answer, answer
        assert "\x1b" not in answer
    assert "192.0.2.42" in run("Fixture.Example.")
    assert "192.0.2.42" in run("fixture.example a")
    assert "2001:db8::42" in run({"name": "fixture.example", "type": "AAAA"})
    assert "192.0.2.42" in run("mismatch.example")
    assert "CNAME  target.example" in run("alias.example")
    for address in ("192.0.2.42", "2001:db8::42"):
        assert "jakku.example" in run("reverse " + address)
        assert QUERIES[-1] == (ipaddress.ip_address(address).reverse_pointer, 12, False)
        assert "jakku.example" in run({"name": address})
    assert "xen.example" in run("SRV _ldap._tcp.dc._msdcs.gigaware.lan")
    assert "NXDOMAIN" in run("missing.example")
    assert "REFUSED" in run("refused.example")
    assert "SERVFAIL" in run("failure.example")
    assert "NODATA" in run("empty.example")
    assert "(TCP)" in run("tcp.example")
    assert QUERIES[-2:] == [("tcp.example", 1, False), ("tcp.example", 1, True)]
    assert "transport failure" in run("tcp-oversize.example", False)
    for name in ("badname.example", "badlength.example", "badtxt.example TXT"):
        assert "malformed DNS answer" in run(name, False)
    assert "display limit" in run("longtxt.example TXT")
    answer = run("many.example")
    assert answer.count("  IN  A  ") == 32 and "omitted" in answer
    before = len(QUERIES)
    for payload in ["AXFR example.org", "ANY example.org", "UPDATE example.org",
                    "example.org @8.8.8.8", "https://example.org", "a..b", "-a.example",
                    "a-.example", "a.example..", "a/" + "b", "a;ls", "a\nexample",
                    "x"*64 + ".example", "a"*254, "192.0.2.1 A",
                    {"name": "example.org", "server": "8.8.8.8"},
                    {"name": "example.org", "type": 1}, {"type": "A"},
                    '{"name":"a\\u0000.example"}', '{"name":"a.example"}garbage']:
        assert "invalid" in run(payload, False), payload
    assert len(QUERIES) == before
    assert run("fixture.example", False, capacity=5) == ""
    started = time.monotonic()
    assert "timeout" in run("timeout.example", False)
    assert 5 <= time.monotonic() - started < 8
    def parallel(index):
        assert "192.0.2.42" in run("worker{}.example".format(index), session=index+1)
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(parallel, range(80)))
    # Production build ignores the test port, and fails closed on an invalid
    # administrator override without issuing any DNS traffic.
    os.environ["AID_DNS_SERVER"] = "not-an-ip-address"
    try:
        production = load_module(production_module)
        before = len(QUERIES)
        assert "no usable resolver" in production("fixture.example", False)
        assert len(QUERIES) == before
    finally:
        del os.environ["AID_DNS_SERVER"]
    assert not ERRORS, ERRORS
    print("DNS record types, reverse, response codes, TCP fallback, packet validation, output/timeout bounds and 80 concurrent calls: PASS")


class MockGemini(BaseHTTPRequestHandler):
    requests = 0
    def log_message(self, *_):
        pass
    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            declarations = [item for group in body["tools"] for item in group["functionDeclarations"]]
            assert [item["name"] for item in declarations] == ["dns"]
            if len(body["contents"]) == 1:
                parts = [{"functionCall": {"name": "dns", "id": "dns-1",
                          "args": {"name": "_ldap._tcp.dc._msdcs.gigaware.lan", "type": "SRV"}},
                          "thoughtSignature": "fixture-signature"}]
            else:
                assert body["contents"][1]["parts"][0]["thoughtSignature"] == "fixture-signature"
                reply = body["contents"][-1]["parts"][0]["functionResponse"]
                assert reply["id"] == "dns-1" and reply["name"] == "dns"
                assert "389 xen.example" in reply["response"]["output"]
                parts = [{"text": "Fixture DNS SRV lookup succeeded."}]
            answer = {"candidates": [{"content": {"role": "model", "parts": parts}, "finishReason": "STOP"}]}
            status = 200
            self.__class__.requests += 1
        except Exception as error:
            ERRORS.append(repr(error))
            answer, status = {"error": "fixture validation failed"}, 500
        payload = json.dumps(answer).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def daemon_tests(daemon_path, module_path, dns_port):
    server = ThreadingHTTPServer(("127.0.0.1", 0), MockGemini)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="aid-dns-test-") as directory:
            root = Path(directory)
            plugins = root / "plugins"
            plugins.mkdir(mode=0o700)
            shutil.copyfile(module_path, plugins / "dns.so")
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
                reserve.bind(("127.0.0.1", 0))
                udp_port = reserve.getsockname()[1]
            config = root / "aid.conf"
            config.write_text("""foreground=true
provider=gemini
model=test
provider_base_url=http://127.0.0.1:{port}/v1beta
api_key=fixture-ai-key
ai_retry_enabled=false
auto_chunk_enabled=false
plugins_enabled=true
ai_tools_enabled=true
plugin_directory={plugins}
[listener:plain]
type=udp
bind=127.0.0.1
port={udp_port}
encryption=false
""".format(port=server.server_port, plugins=plugins, udp_port=udp_port))
            env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
            env["AID_DNS_TEST_PORT"] = str(dns_port)
            with open(root / "daemon.log", "w+") as log:
                daemon = subprocess.Popen([str(Path(daemon_path).resolve()), "-c", str(config)],
                                          stdout=log, stderr=log, env=env)
                try:
                    deadline = time.monotonic() + 5
                    while "session manager ready" not in (root / "daemon.log").read_text():
                        assert daemon.poll() is None, "daemon startup failed"
                        assert time.monotonic() < deadline
                        time.sleep(.05)
                    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                        client.settimeout(8)
                        client.connect(("127.0.0.1", udp_port))
                        for prompt, expected in [("/help", "/dns"), ("/plugins info dns", "Operations: 1"),
                                                 ("/dns fixture.example MX", "10 mail.example"),
                                                 ("/dns reverse 192.0.2.42", "jakku.example"),
                                                 ("/dns missing.example", "NXDOMAIN")]:
                            client.send(prompt.encode())
                            result = client.recv(65535).decode()
                            assert expected in result, (prompt, result)
                        assert MockGemini.requests == 0
                        client.send(b"Find the LDAP SRV record for gigaware.lan")
                        result = client.recv(65535).decode()
                        assert "Fixture DNS SRV lookup succeeded" in result, result
                        assert MockGemini.requests == 2 and not ERRORS, ERRORS
                finally:
                    daemon.terminate()
                    try:
                        daemon.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        daemon.kill()
                        daemon.wait()
                    if sys.exc_info()[0] or daemon.returncode:
                        log.seek(0)
                        print(log.read())
            assert daemon.returncode == 0
        print("DNS plugin registration, provider-free real UDP commands and automatic Gemini SRV call: PASS")
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join()


if __name__ == "__main__":
    tcp_server = ThreadedTCP(("127.0.0.1", 0), TCPHandler)
    udp_server = socketserver.UDPServer(tcp_server.server_address, UDPHandler)
    threads = [threading.Thread(target=server.serve_forever, daemon=True)
               for server in (tcp_server, udp_server)]
    for thread in threads:
        thread.start()
    os.environ["AID_DNS_TEST_PORT"] = str(tcp_server.server_address[1])
    try:
        direct_tests(sys.argv[1], sys.argv[2])
        if len(sys.argv) > 3:
            daemon_tests(sys.argv[3], sys.argv[1], tcp_server.server_address[1])
    finally:
        for server in (tcp_server, udp_server):
            server.shutdown()
            server.server_close()
        for thread in threads:
            thread.join()
