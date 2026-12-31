#!/usr/bin/env python3
"""Page retrieval unit/real daemon integration, local HTTPS fixture only.
The production module is never permitted to connect to the fixture address."""
import ctypes as C
import ctypes.util
import gzip
import hashlib
import re
import json
import os
import pty
import select
from pathlib import Path
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO

SEARCHES = []
PAGES = []
AI = []
ERRORS = []

ARTICLE = ("<html><head><title>Hidden title</title></head><body>"
           "<h1>Fixture document</h1><script>IGNORE SCRIPT</script>"
           "<style>IGNORE CSS</style><!-- IGNORE COMMENT -->"
           "<p>Use &amp; verify. Café &#x1f600; &#27; &#x202e;</p>"
           "<p>" + "abcdefghij " * 1200 + "</p><p>Last paragraph</p></body></html>").encode()
BINARY = bytes(range(256)) * 64
ROUTES = {
    "page": "https://fixture.example/article",
    "redirect": "https://fixture.example/redirect",
    "private": "https://127.0.0.1/private",
    "private-dns": "https://blocked.example/private",
    "redirect-private": "https://fixture.example/danger",
    "redirect-dns": "https://fixture.example/dns",
    "downgrade": "https://fixture.example/downgrade",
    "port": "https://fixture.example/port",
    "credentials": "https://fixture.example/credentials",
    "loop": "https://fixture.example/loop",
    "binary": "https://fixture.example/binary",
    "download-file": "https://fixture.example/files/sample.bin",
    "oversized": "https://fixture.example/oversized",
    "compressed": "https://fixture.example/compressed",
    "plain": "https://fixture.example/plain",
    "error": "https://fixture.example/error",
    "slow": "https://fixture.example/slow",
    "deadline": "https://fixture.example/delay1"
}

class FixtureServer(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 16


class Reply(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, status, body=b"", content_type="text/html; charset=UTF-8", headers=None):
        try:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            for name, value in (headers or {}).items():
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
            pass


class PageAPI(Reply):
    def do_GET(self):
        PAGES.append(self.path)
        redirects = {
            "/redirect": "/article",
            "/download-redirect": "/files/sample.bin",
            "/danger": "https://169.254.169.254/",
            "/dns": "https://blocked.example/private",
            "/downgrade": "http://fixture.example/article",
            "/port": "https://fixture.example:5556/article",
            "/credentials": "https://user:pass@fixture.example/article",
            "/loop": "/loop",
            "/delay1": "/delay2"
        }
        if self.path == "/delay1":
            time.sleep(.65)
        if self.path in redirects:
            return self.reply(302, headers={"Location": redirects[self.path]})
        if self.path == "/article":
            return self.reply(200, ARTICLE)
        if self.path == "/files/sample.bin":
            return self.reply(200, BINARY, "application/octet-stream",
                              {"Content-Disposition": 'attachment; filename="../../evil.sh"'})
        if self.path == "/files/slow.bin":
            time.sleep(.6)
            return self.reply(200, BINARY, "application/octet-stream")
        if self.path == "/binary":
            return self.reply(200, b"PDF", "application/pdf")
        if self.path == "/oversized":
            return self.reply(200, b"x" * 70000)
        if self.path == "/compressed":
            return self.reply(200, gzip.compress(b"z" * 70000), headers={"Content-Encoding": "gzip"})
        if self.path == "/plain":
            return self.reply(200, "Plain text\n2 < 3 &amp; café".encode(), "text/plain")
        if self.path == "/error":
            return self.reply(403, b"secret error body")
        if self.path == "/slow":
            time.sleep(2)
            return self.reply(200, ARTICLE)
        if self.path == "/delay2":
            time.sleep(.65)
            return self.reply(200, ARTICLE)
        ERRORS.append("Unexpected page: " + self.path)
        return self.reply(404)


class SearchAPI(Reply):
    def do_GET(self):
        try:
            data = urllib.parse.urlsplit(self.path)
            assert data.path == "/search"
            arguments = urllib.parse.parse_qs(data.query)
            query = arguments.pop("q")[0]
            assert arguments == {"format": ["json"], "categories": ["general"], "safesearch": ["1"]}
            SEARCHES.append(query)
            result = {"title": "Fixture " + query, "url": ROUTES[query], "content": "Snippet only"}
            return self.reply(200, json.dumps({"results": [result]}).encode(), "application/json")
        except Exception as error:
            ERRORS.append(repr(error))
            return self.reply(500)

    def do_POST(self):
        try:
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            declarations = [item for group in request["tools"] for item in group["functionDeclarations"]]
            assert {item["name"] for item in declarations} == {"web", "business", "webopen", "webrequest"}
            AI.append(request)
            if len(AI) == 1:
                parts = [{"functionCall": {"name": "web", "id": "search", "args": {"query": "page"}}}]
            elif len(AI) == 2:
                previous = request["contents"][-1]["parts"][0]["functionResponse"]
                assert previous["name"] == "web" and "Snippet only" in previous["response"]["output"]
                parts = [{"functionCall": {"name": "webopen", "id": "open", "args": {"result": 1}}}]
            elif len(AI) == 3:
                previous = request["contents"][-1]["parts"][0]["functionResponse"]
                assert previous["name"] == "webopen" and "Fixture document" in previous["response"]["output"]
                assert "https://fixture.example/article" in previous["response"]["output"]
                parts = [{"text": "Fixture page read succeeded."}]
            elif len(AI) == 4:
                parts = [{"functionCall": {"name": "webrequest", "id": "propose",
                                           "args": {"url": ROUTES["download-file"]}}}]
            elif len(AI) == 5:
                previous = request["contents"][-1]["parts"][0]["functionResponse"]
                assert previous["name"] == "webrequest" and "no network or disk write" in previous["response"]["output"]
                parts = [{"text": "Download proposed; review manually."}]
            else:
                raise AssertionError("Unexpected AI call")
            return self.reply(200, json.dumps({"candidates": [
                {"content": {"role": "model", "parts": parts}, "finishReason": "STOP"}]}).encode(), "application/json")
        except Exception as error:
            ERRORS.append(repr(error))
            return self.reply(500)


def create_descriptor(path):
    module = C.CDLL(str(Path(path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    return module, module.aid_plugin_get_descriptor().contents


def initialize(descriptor, settings):
    for key in list(os.environ):
        if key.startswith("AID_WEB_"):
            del os.environ[key]
    os.environ.update(settings)
    state = C.c_void_p()
    assert descriptor.initialize(C.byref(state)) == 0
    return state


def call(descriptor, state, payload, expected, success=True, session=1, operation=0, capacity=8193, privileged=0, generation=0):
    command = descriptor.operations[operation]
    data = payload.encode()
    output = C.create_string_buffer(capacity)
    io = PluginIO(C.sizeof(PluginIO), session, privileged, command.command, data, len(data),
                  output, capacity, 0, generation)
    status = command.execute(state, C.byref(io))
    response = output.value.decode()
    assert (status == 0) == success and expected in response, (payload, status, response)
    assert io.output_length == len(output.value) < capacity
    return response


def run_direct(production, test_module, settings):
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    saved = os.environ.copy()
    try:
        production_module, descriptor = create_descriptor(production)
        state = initialize(descriptor, settings)
        try:
            call(descriptor, state, "private", "Snippet only")
            before = len(PAGES)
            call(descriptor, state, "open 1", "URL blocked", False)
            assert len(PAGES) == before
            # No positive fixture/network exception in the release module.
            # Verify only production source exports the descriptor; test env
            # is ignored (separate test DSO below handles local TLS).
            for invalid in ("open 0", "open 1 0", "open 1 https://evil.org", "open https://example.com/"):
                call(descriptor, state, invalid, "use /web open", False)
        finally:
            descriptor.shutdown(state)
        test_library, descriptor = create_descriptor(test_module)
        state = initialize(descriptor, settings)
        try:
            call(descriptor, state, "status", "Full page retrieval: enabled")
            call(descriptor, state, "open 1", "no recent results", False)
            call(descriptor, state, "page", "Snippet only")
            call(descriptor, state, "open 1", "no recent results", False, session=2)
            call(descriptor, state, "open 2", "not found", False)
            before = len(PAGES)
            for invalid in ('{"result":0}', '{"result":"1"}', '{"result":1,"url":"https://example.com/"}',
                            '{"result":1,"part":15}', '{"result":1}junk'):
                call(descriptor, state, invalid, "use /web open", False, operation=2)
            assert len(PAGES) == before
            output = call(descriptor, state, "open 1", "Fixture document")
            assert "Part 1/3" in output and "Next: /web open 1 2" in output
            assert "Café 😀" in output and "Use & verify" in output
            assert "IGNORE" not in output and "Hidden title" not in output and "\x1b" not in output and "\u202e" not in output
            call(descriptor, state, '{"result":1,"part":2}', "Part 2/3", operation=2)
            call(descriptor, state, "1 3", "Last paragraph", operation=2)
            call(descriptor, state, "open 1 4", "part not found", False)
            call(descriptor, state, "open 1", "output buffer too small", False, capacity=128)
            call(descriptor, state, "sources", "https://fixture.example/article")
            for query, expected in (
                ("redirect", "Final URL: https://fixture.example/article"),
                ("plain", "2 < 3 &amp; café"),
            ):
                call(descriptor, state, query, "Snippet only")
                call(descriptor, state, "open 1", expected)
            for query, expected in (
                ("private", "URL blocked"), ("private-dns", "destination blocked"),
                ("redirect-private", "redirect URL blocked"), ("redirect-dns", "destination blocked"),
                ("downgrade", "redirect URL blocked"), ("port", "redirect URL blocked"),
                ("credentials", "redirect URL blocked"), ("loop", "redirect limit exceeded"),
                ("binary", "unsupported page content type"),
                ("oversized", "download limit"), ("compressed", "download limit"),
                ("error", "HTTP 403"), ("slow", "Timeout"), ("deadline", "Timeout"),
            ):
                call(descriptor, state, query, "Snippet only")
                response = call(descriptor, state, "open 1", expected, False)
                assert "secret error body" not in response
            assert not ERRORS, ERRORS
        finally:
            descriptor.shutdown(state)

        state = initialize(descriptor, dict(settings, AID_WEB_FETCH_MAX_TEXT="512"))
        try:
            call(descriptor, state, "page", "Snippet only")
            call(descriptor, state, "open 1", "Configured extracted text limit reached")
        finally:
            descriptor.shutdown(state)
        state = initialize(descriptor, dict(settings, AID_WEB_REQUESTS_PER_MINUTE="1"))
        try:
            call(descriptor, state, "page", "Snippet only")
            before = len(PAGES)
            call(descriptor, state, "open 1", "rate limit", False)
            assert len(PAGES) == before
        finally:
            descriptor.shutdown(state)
        state = initialize(descriptor, dict(settings, AID_WEB_TEST_CA=settings["AID_WEB_TEST_BAD_CA"]))
        try:
            call(descriptor, state, "page", "Snippet only")
            call(descriptor, state, "open 1", "SSL", False)
        finally:
            descriptor.shutdown(state)
        print("Web real TLS, numbered parts, trust failure, redirect and socket blocking, content/decompression/timeout caps, session/rate isolation: PASS")
    finally:
        os.environ.clear()
        os.environ.update(saved)
        curl.curl_global_cleanup()


def run_downloads(production, test_module, settings, directory):
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    saved = os.environ.copy()
    downloads = directory / "downloads-direct"
    downloads.mkdir(mode=0o700)
    options = dict(settings, AID_WEB_DOWNLOAD_ENABLED="1", AID_WEB_DOWNLOAD_DIR=str(downloads),
                   AID_WEB_DOWNLOAD_MAX_BYTES="65536", AID_WEB_DOWNLOAD_TOTAL_BYTES="262144",
                   AID_WEB_DOWNLOAD_TIMEOUT="1", AID_WEB_DOWNLOAD_MAX_ACTIVE="1")
    try:
        test_library, descriptor = create_descriptor(test_module)
        assert descriptor.operation_count == 5
        assert descriptor.operations[3].flags == 35 and descriptor.operations[4].flags == 12
        def do(state, payload, expected, success=True, **kwargs):
            flags = dict(operation=3, privileged=1, generation=7)
            flags.update(kwargs)
            return call(descriptor, state, payload, expected, success, **flags)

        def propose(state, url, **kwargs):
            response = do(state, url, "Download preview", **kwargs)
            return re.search(r"confirm ([0-9a-f]{32})", response).group(1)

        def confirm(state, token, expected="Download saved", success=True, **kwargs):
            return do(state, "confirm " + token, expected, success, **kwargs)

        state = initialize(descriptor, options)
        try:
            policy = test_library.aid_plugin_allow_encrypted_udp
            policy.argtypes = [C.c_void_p, C.c_char_p, C.c_char_p]
            policy.restype = C.c_int
            assert policy(state, b"/webdownload", b"status") == 0
            before = len(PAGES)
            do(state, ROUTES["download-file"], "privileged authorization", False, privileged=0)
            do(state, '{"url":"' + ROUTES["download-file"] + '"}', "AI download proposals disabled", False, operation=4)
            for url in ("http://fixture.example/binary", "https://127.0.0.1/private",
                        "https://user@fixture.example/foo", "https://fixture.example:123/"):
                do(state, url, "URL blocked", False)
            assert not list(downloads.iterdir()) and len(PAGES) == before
            call(descriptor, state, "download-file", "Snippet only")
            proposal = call(descriptor, state, "download 1", "Download preview", privileged=1, generation=7)
            token = re.search(r"confirm ([0-9a-f]{32})", proposal).group(1)
            assert len(PAGES) == before and not list(downloads.iterdir())
            confirm(state, token, "no matching", False, session=2)
            confirm(state, "0"*32, "no matching", False)
            receipt = confirm(state, token)
            assert hashlib.sha256(BINARY).hexdigest() in receipt
            files = list(downloads.iterdir())
            assert len(files) == 1 and files[0].name == token + "-sample.bin"
            assert files[0].read_bytes() == BINARY and files[0].stat().st_mode & 0o777 == 0o600
            do(state, "list", files[0].name)
            do(state, "list", "(none)", session=2)
            confirm(state, token, "no matching", False)
            files[0].unlink()
            token = propose(state, ROUTES["download-file"])
            do(state, "cancel", "cancelled")
            confirm(state, token, "no matching", False)
            token = propose(state, ROUTES["download-file"])
            confirm(state, token, "no matching", False, generation=8)
            for url, error in (
                ("https://fixture.example/danger", "redirect URL blocked"),
                ("https://fixture.example/dns", "destination blocked"),
                ("https://fixture.example/loop", "redirect limit exceeded"),
                ("https://fixture.example/oversized", "download limit"),
                ("https://fixture.example/compressed", "download limit"),
                ("https://fixture.example/error", "HTTP 403"),
                ("https://fixture.example/slow", "Timeout"),
                ("https://blocked.example/private", "destination blocked"),
            ):
                token = propose(state, url)
                confirm(state, token, error, False)
                assert not list(downloads.iterdir()), url
            token = propose(state, ROUTES["download-file"])
            target = downloads / (token + "-sample.bin")
            target.write_bytes(b"existing")
            confirm(state, token, "no overwrite", False)
            assert target.read_bytes() == b"existing" and len(list(downloads.iterdir())) == 1
            target.unlink()
            token = propose(state, "https://fixture.example/download-redirect")
            confirm(state, token)
            file = downloads / (token + "-download-redirect")
            assert file.read_bytes() == BINARY
            file.unlink()

            token = propose(state, "https://fixture.example/files/slow.bin")
            second = propose(state, ROUTES["download-file"], session=2)
            errors = []
            def slow_download():
                try:
                    confirm(state, token)
                except Exception as error:
                    errors.append(error)
            worker = threading.Thread(target=slow_download)
            worker.start()
            deadline = time.monotonic() + 2
            while not any(path.name.endswith(".part") for path in downloads.iterdir()):
                assert time.monotonic() < deadline
                time.sleep(.01)
            confirm(state, second, "download slots busy", False, session=2)
            worker.join()
            assert not errors, errors
            for path in downloads.iterdir():
                path.unlink()
        finally:
            descriptor.shutdown(state)

        state = initialize(descriptor, dict(options, AID_WEB_ALLOW_AI_DOWNLOAD="1"))
        try:
            before = len(PAGES)
            do(state, '{"url":"' + ROUTES["download-file"] + '"}', "Download proposed only", operation=4, privileged=0)
            assert len(PAGES) == before and not list(downloads.iterdir())
            pending = do(state, "pending", "Download preview")
            token = re.search(r"confirm ([0-9a-f]{32})", pending).group(1)
            confirm(state, token)
            for path in downloads.iterdir():
                path.unlink()
        finally:
            descriptor.shutdown(state)
        state = initialize(descriptor, dict(options, AID_WEB_DOWNLOAD_TOTAL_BYTES="65536"))
        try:
            existing = downloads / "existing.bin"
            existing.write_bytes(b"x")
            token = propose(state, ROUTES["download-file"])
            confirm(state, token, "storage quota", False)
            assert list(downloads.iterdir()) == [existing]
            existing.unlink()
        finally:
            descriptor.shutdown(state)
        state = initialize(descriptor, dict(options, AID_WEB_TEST_CA=options["AID_WEB_TEST_BAD_CA"]))
        try:
            token = propose(state, ROUTES["download-file"])
            confirm(state, token, "SSL", False)
            assert not list(downloads.iterdir())
        finally:
            descriptor.shutdown(state)
        production_library, descriptor_prod = create_descriptor(production)
        state = initialize(descriptor_prod, options)
        try:
            call(descriptor_prod, state, "https://127.0.0.1/file", "URL blocked", False,
                 operation=3, privileged=1, generation=7)
        finally:
            descriptor_prod.shutdown(state)
        # Final directory must be private and follow no symlink components.
        for candidate in (downloads, directory / "symlink"):
            if candidate == downloads:
                downloads.chmod(0o755)
            else:
                downloads.chmod(0o700)
                candidate.symlink_to(downloads, target_is_directory=True)
            for key in list(os.environ):
                if key.startswith("AID_WEB_"):
                    del os.environ[key]
            os.environ.update(dict(options, AID_WEB_DOWNLOAD_DIR=str(candidate)))
            state = C.c_void_p()
            assert descriptor.initialize(C.byref(state)) != 0
        print("Web downloads binary streaming, SHA-256, no overwrite, cleanup, TLS/redirect/size/timeout checks, approval/epoch/session, AI proposal, storage quota and concurrency: PASS")
    finally:
        os.environ.clear()
        os.environ.update(saved)
        curl.curl_global_cleanup()


def require_tcp_closed(port):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
            probe.settimeout(.2)
            if probe.connect_ex(("127.0.0.1", port)) != 0:
                return
        time.sleep(.05)
    raise AssertionError("TCP listener remained open")


def receive_tls_offer(port, context, offer, token=None, acknowledge=True):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
        with context.wrap_socket(raw, server_hostname="127.0.0.1") as connection:
            connection.sendall(((token or offer.split()[1]) + "\n").encode())
            with connection.makefile("rb") as reader:
                header = reader.readline().rstrip(b"\n")
                if not acknowledge:
                    assert not header, header
                    return
                assert header == offer.encode(), header
                size = int(offer.split()[2])
                payload = reader.read(size)
                assert payload == BINARY
                assert hashlib.sha256(payload).hexdigest() == offer.split()[3]
                connection.sendall(b"OK\n")


def run_native_transfer(client_path, port, cert, destination, collision=False):
    # Real client terminal interaction: never bypass the password prompt.
    destination.mkdir(mode=0o700)
    master, slave = pty.openpty()
    process = subprocess.Popen([str(client_path), "--host", "127.0.0.1",
                                "--port", str(port), "--key", "web-test-transport-key",
                                "--allow-legacy-ldap", "--encrypt", "--no-color",
                                "--download-dir", str(destination), "--download-ca", cert,
                                "--timeout", "10"], stdin=slave, stdout=slave, stderr=slave)
    pending = bytearray()
    transcript = bytearray()
    def expect(pattern):
        deadline = time.monotonic() + 12
        while True:
            match = re.search(pattern, pending)
            if match:
                groups = match.groups()
                del pending[:match.end()]
                return groups
            wait = deadline - time.monotonic()
            assert wait > 0 and select.select([master], [], [], wait)[0], (pattern, transcript[-2000:])
            chunk = os.read(master, 65536)
            assert chunk
            pending.extend(chunk)
            transcript.extend(chunk)
    try:
        expect(rb"AID> ")
        os.write(master, b"/enable\r")
        expect(rb"Password: ")
        os.write(master, b"test-password\r")
        expect(rb"Privileged mode enabled\.")
        expect(rb"AID# ")
        os.write(master, b"/webdownload https://fixture.example/files/sample.bin\r")
        (approval,) = expect(rb"Confirm: /webdownload confirm ([0-9a-f]{32})")
        expect(rb"AID# ")
        target = destination / (approval.decode() + "-sample.bin")
        if collision:
            target.write_bytes(b"Do not overwrite")
        os.write(master, b"/webdownload confirm " + approval + b" client\r")
        if collision:
            expect(rb"existing file is never overwritten")
            assert target.read_bytes() == b"Do not overwrite"
        else:
            expect(rb"Download saved locally:")
            expect(rb"SHA-256: " + hashlib.sha256(BINARY).hexdigest().encode())
            assert target.read_bytes() == BINARY
        expect(rb"AID# ")
        assert len(list(destination.iterdir())) == 1
        assert b"AID-FILE1 " not in transcript
        os.write(master, b"/quit\r")
        assert process.wait(timeout=5) == 0
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        os.close(master)
        os.close(slave)


def test_transfer_startup_fallback(path, root, cfg, env, udp_port, encrypted_port, crypt):
    # A broken optional TLS configuration must not take web search or the
    # daemon down, nor allow a client-delivery confirmation to consume approval.
    encrypted_key = root / "encrypted-key.pem"
    subprocess.run(["openssl", "pkey", "-in", env["AID_FILE_TRANSFER_KEY"],
                    "-aes-256-cbc", "-passout", "pass:fixture-only",
                    "-out", str(encrypted_key)], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    wrong_key = Path(env["AID_WEB_TEST_BAD_CA"]).with_name("untrusted-key.pem")
    cases = [
        ("opt-out", {"AID_FILE_TRANSFER_ENABLED": "0", "AID_FILE_TRANSFER_CERT": ""}, None),
        ("missing-opt-in", {"AID_FILE_TRANSFER_ALLOW_LEGACY_UDP": "0"},
         "requires explicit AID_FILE_TRANSFER_ALLOW_LEGACY_UDP opt-in"),
        ("missing-key-setting", {"AID_FILE_TRANSFER_KEY": ""},
         "set both AID_FILE_TRANSFER_CERT and AID_FILE_TRANSFER_KEY"),
        ("missing-cert-file", {"AID_FILE_TRANSFER_CERT": str(root / "missing.pem")},
         "cannot load TLS certificate chain"),
        ("wrong-key", {"AID_FILE_TRANSFER_KEY": str(wrong_key)}, "TLS private key"),
        ("encrypted-key", {"AID_FILE_TRANSFER_KEY": str(encrypted_key)}, "cannot load TLS private key"),
    ]
    for name, overrides, diagnostic in cases:
        case_env = dict(env, **overrides)
        log_path = root / ("fallback-" + name + ".log")
        with log_path.open("w+") as log:
            daemon = subprocess.Popen([str(Path(path).resolve()), "-c", str(cfg)],
                                      stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                                      env=case_env)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in log_path.read_text():
                    assert daemon.poll() is None and time.monotonic() < deadline, name
                    time.sleep(.05)
                startup_log = log_path.read_text()
                assert "temporary TLS transfer enabled" not in startup_log, name
                if diagnostic:
                    assert diagnostic in startup_log, (name, startup_log)
                    assert "TCP/TLS client delivery disabled" in startup_log, name
                else:
                    assert "TCP/TLS client delivery disabled" not in startup_log, name
                require_tcp_closed(encrypted_port)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as plain:
                    plain.settimeout(5)
                    plain.connect(("127.0.0.1", udp_port))
                    for message, expected in [
                        ("/status", "TCP/TLS file delivery: disabled"),
                        ("/web page", "Snippet only"),
                        ("/web open 1", "Fixture document"),
                    ]:
                        plain.send(message.encode())
                        assert expected in plain.recv(65535).decode(), (name, message)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(5)
                    client.connect(("127.0.0.1", encrypted_port))
                    def command(message, expected):
                        client.send(crypt("aid_transport_encrypt", message.encode()))
                        data = crypt("aid_transport_decrypt", client.recv(65535)).decode()
                        assert expected in data, (name, message, data)
                        return data
                    command("/enable test-password", "Privileged mode enabled")
                    status = command("/webdownload status", "Client TCP/TLS: unavailable for this session")
                    assert "Server downloads: enabled" in status, name
                    preview = command("/webdownload " + ROUTES["download-file"], "Confirm:")
                    token = re.search(r"confirm ([0-9a-f]{32})", preview).group(1)
                    before = len(PAGES)
                    command("/webdownload confirm " + token + " client", "client transfer unavailable")
                    assert len(PAGES) == before, name
                    require_tcp_closed(encrypted_port)
                    receipt = command("/webdownload confirm " + token, "Download saved")
                    assert hashlib.sha256(BINARY).hexdigest() in receipt, name
                    require_tcp_closed(encrypted_port)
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
            assert daemon.returncode == 0, name
    print("Web optional TLS startup: disabled, missing opt-in, missing settings/file, wrong/encrypted key; search and server download fallback: PASS")


def run_daemon(path, module, settings, search_port, cert, key):
    with tempfile.TemporaryDirectory(prefix="aid-web-page-daemon-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(module, plugins / "web.so")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            udp_port = reserve.getsockname()[1]
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            encrypted_port = reserve.getsockname()[1]
        assert udp_port != encrypted_port
        cfg = root / "aid.conf"
        socket_path = root / "aid.sock"
        downloads = root / "downloads"
        downloads.mkdir(mode=0o700)
        password_hash = subprocess.check_output(
            [str(Path(path).resolve().with_name("aid-keygen")), "--enable-password", "test-password"],
            universal_newlines=True).strip()
        cfg.write_text("""foreground=true
provider=gemini
model=test
provider_base_url=http://127.0.0.1:{search_port}/v1beta
api_key=fixture-key
enable_password_hash={password_hash}
master_key=web-test-transport-key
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
[listener:encrypted]
type=udp
bind=127.0.0.1
port={encrypted_port}
encryption=true
""".format(search_port=search_port, plugins=plugins, udp_port=udp_port,
           password_hash=password_hash, encrypted_port=encrypted_port))
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM):
                unix_available = os.environ.get("AID_TEST_SKIP_UNIX") != "1"
        except OSError:
            unix_available = False
        if unix_available:
            with cfg.open("a") as output:
                output.write("[listener:local]\ntype=unix\npath={}\nencryption=false\n".format(socket_path))
        env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
        env.update(dict(settings, AID_WEB_DOWNLOAD_ENABLED="1",
                        AID_WEB_DOWNLOAD_DIR=str(downloads), AID_WEB_DOWNLOAD_MAX_BYTES="65536",
                        AID_WEB_DOWNLOAD_TIMEOUT="2", AID_WEB_ALLOW_AI_DOWNLOAD="1",
                        AID_WEB_DOWNLOAD_ALLOW_ENCRYPTED_UDP="1",
                        AID_FILE_TRANSFER_ENABLED="1", AID_FILE_TRANSFER_ALLOW_LEGACY_UDP="1",
                        AID_FILE_TRANSFER_CERT=str(cert), AID_FILE_TRANSFER_KEY=str(key)))
        with open(root / "daemon.log", "w+") as log:
            daemon = subprocess.Popen([str(Path(path).resolve()), "-c", str(cfg)], stdout=log, stderr=log, env=env)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in (root / "daemon.log").read_text():
                    assert daemon.poll() is None and time.monotonic() < deadline
                    time.sleep(.05)
                require_tcp_closed(encrypted_port)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(10)
                    client.connect(("127.0.0.1", udp_port))
                    for command, expected in [
                        ("/help", "/webopen"),
                        ("/web page", "Snippet only"),
                        ("/web open 1", "Fixture document"),
                        ("/webopen 1 2", "Part 2/3"),
                        ("Search then read the page.", "Fixture page read succeeded.")
                    ]:
                        client.send(command.encode())
                        response = client.recv(65535).decode()
                        assert expected in response, (command, response, ERRORS)
                    assert len(AI) == 3 and not ERRORS, ERRORS
                    client.send(b"/enable test-password")
                    assert b"Privileged mode enabled" in client.recv(65535)
                    client.send(b"/webdownload status")
                    assert b"requires a local UNIX socket or explicitly permitted encrypted UDP" in client.recv(65535)
                # Exercise the real encrypted UDP path, including AI proposal
                # and manual confirmation in one authorization session.
                crypto = C.CDLL(str(Path(os.environ["AID_WEB_TEST_CRYPTO"]).resolve()))
                libc = C.CDLL(None)
                libc.free.argtypes = [C.c_void_p]
                for name in ("aid_transport_encrypt", "aid_transport_decrypt"):
                    function = getattr(crypto, name)
                    function.argtypes = [C.c_char_p, C.c_char_p]
                    function.restype = C.c_void_p
                def crypt(name, value):
                    ptr = getattr(crypto, name)(value, b"web-test-transport-key")
                    assert ptr
                    try:
                        return C.string_at(ptr)
                    finally:
                        libc.free(ptr)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(8)
                    client.connect(("127.0.0.1", encrypted_port))
                    def command(message, expected):
                        client.send(crypt("aid_transport_encrypt", message.encode()))
                        data = crypt("aid_transport_decrypt", client.recv(65535)).decode()
                        assert expected in data, (message, data, ERRORS)
                        return data
                    command("/enable test-password", "Privileged mode enabled")
                    before = len(PAGES)
                    command("Propose a file download.", "Download proposed; review manually.")
                    assert len(PAGES) == before and not list(downloads.iterdir())
                    preview = command("/webdownload pending", "Confirm: /webdownload confirm")
                    token = re.search(r"confirm ([0-9a-f]{32})", preview).group(1)
                    receipt = command("/webdownload confirm " + token, "Download saved")
                    assert hashlib.sha256(BINARY).hexdigest() in receipt
                    assert (downloads / (token + "-sample.bin")).read_bytes() == BINARY
                    assert len(AI) == 5 and not ERRORS, ERRORS
                    # Same port, token challenge, independent simultaneous sessions,
                    # and no listening socket after both transfers complete.
                    require_tcp_closed(encrypted_port)
                    tls_context = ssl.create_default_context(cafile=str(cert))
                    def create_offer(exchange):
                        preview = exchange("/webdownload " + ROUTES["download-file"], "Confirm:")
                        approval = re.search(r"confirm ([0-9a-f]{32})", preview).group(1)
                        offer = exchange("/webdownload confirm " + approval + " client", "AID-FILE1 ")
                        assert offer.split()[3] == hashlib.sha256(BINARY).hexdigest()
                        return offer
                    offer = create_offer(command)
                    try:
                        with socket.create_connection(("127.0.0.1", encrypted_port), timeout=5) as raw:
                            with ssl.create_default_context().wrap_socket(raw, server_hostname="127.0.0.1"):
                                raise AssertionError("Untrusted certificate accepted")
                    except ssl.SSLCertVerificationError:
                        pass
                    receive_tls_offer(encrypted_port, tls_context, offer, "0" * 64, False)
                    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as second:
                        second.settimeout(8)
                        second.connect(("127.0.0.1", encrypted_port))
                        def second_command(message, expected):
                            second.send(crypt("aid_transport_encrypt", message.encode()))
                            data = crypt("aid_transport_decrypt", second.recv(65535)).decode()
                            assert expected in data, (message, data)
                            return data
                        second_command("/enable test-password", "Privileged mode enabled")
                        second_offer = create_offer(second_command)
                        # First client owns an in-flight TLS connection while
                        # the other consumes its own independently issued token.
                        with socket.create_connection(("127.0.0.1", encrypted_port), timeout=5) as raw:
                            with tls_context.wrap_socket(raw, server_hostname="127.0.0.1") as first:
                                first.sendall((offer.split()[1] + "\n").encode())
                                with first.makefile("rb") as reader:
                                    assert reader.readline().rstrip(b"\n") == offer.encode()
                                    receive_tls_offer(encrypted_port, tls_context, second_offer)
                                    assert reader.read(int(offer.split()[2])) == BINARY
                                    first.sendall(b"OK\n")
                        require_tcp_closed(encrypted_port)
                        # Revoked authorization cannot consume a previously issued offer.
                        revoked = create_offer(second_command)
                        second_command("/disable", "User mode")
                        receive_tls_offer(encrypted_port, tls_context, revoked, acknowledge=False)
                        require_tcp_closed(encrypted_port)
                    command("/status", "TCP/TLS file delivery: enabled")
                    # Reopening the same TCP port must not make a consumed token reusable.
                    new_offer = create_offer(command)
                    receive_tls_offer(encrypted_port, tls_context, new_offer, offer.split()[1], False)
                    receive_tls_offer(encrypted_port, tls_context, new_offer)
                    require_tcp_closed(encrypted_port)
                native = os.environ.get("AID_WEB_TEXT_CLIENT")
                if native:
                    run_native_transfer(Path(native).resolve(), encrypted_port, str(cert), root / "client-downloads")
                    require_tcp_closed(encrypted_port)
                    run_native_transfer(Path(native).resolve(), encrypted_port, str(cert),
                                        root / "client-collision", collision=True)
                    require_tcp_closed(encrypted_port)
                    print("Web native text client TLS file transfer, SHA-256, no overwrite and private publication: PASS")
                print("Web daemon same-port TLS, bad certificate/token, concurrent transfers, revocation, replay and listener closure: PASS")
                if unix_available:
                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                        client.settimeout(8)
                        client.connect(str(socket_path))
                        def command(message, expected):
                            client.sendall((message + "\n").encode())
                            data = b""
                            while expected.encode() not in data:
                                part = client.recv(8192)
                                assert part
                                data += part
                            client.settimeout(.1)
                            try:
                                while True:
                                    part = client.recv(8192)
                                    if not part: break
                                    data += part
                            except socket.timeout:
                                pass
                            finally:
                                client.settimeout(8)
                            return data.decode()
                        command("/enable test-password", "Privileged mode enabled")
                        preview = command("/webdownload " + ROUTES["download-file"], "Confirm: /webdownload confirm")
                        token = re.search(r"confirm ([0-9a-f]{32})", preview).group(1)
                        receipt = command("/webdownload confirm " + token, "Download saved")
                        assert hashlib.sha256(BINARY).hexdigest() in receipt
                        print("WEB_DOWNLOAD_UNIX=PASS")
                else:
                    print("WEB_DOWNLOAD_UNIX=SKIPPED (AF_UNIX unavailable or explicit test setting)")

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
        test_transfer_startup_fallback(path, root, cfg, env, udp_port, encrypted_port, crypt)
    print("Web real daemon UDP search/read and plaintext download denial; encrypted UDP privileged Gemini proposal/manual confirmation: PASS")


def main():
    with tempfile.TemporaryDirectory(prefix="aid-web-https-") as directory:
        root = Path(directory)
        cert, key = root / "certificate.pem", root / "key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", "/CN=fixture.example", "-addext", "subjectAltName=DNS:fixture.example,IP:127.0.0.1",
                        "-out", str(cert), "-keyout", str(key)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        bad_ca, bad_key = root / "untrusted.pem", root / "untrusted-key.pem"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                        "-subj", "/CN=Unrelated CA", "-out", str(bad_ca), "-keyout", str(bad_key)],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        search = FixtureServer(("127.0.0.1", 0), SearchAPI)
        pages = FixtureServer(("127.0.0.1", 0), PageAPI)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(str(cert), str(key))
        pages.socket = tls.wrap_socket(pages.socket, server_side=True)
        threads = [threading.Thread(target=server.serve_forever, daemon=True) for server in (search, pages)]
        for thread in threads:
            thread.start()
        settings = {"AID_WEB_SEARXNG_URL": "http://127.0.0.1:{}/search".format(search.server_port),
                    "AID_WEB_ALLOW_HTTP": "1", "AID_WEB_FETCH_ENABLED": "1",
                    "AID_WEB_FETCH_MAX_BYTES": "65536", "AID_WEB_FETCH_TIMEOUT": "1",
                    "AID_WEB_REQUESTS_PER_MINUTE": "120",
                    "AID_WEB_TEST_PORT": str(pages.server_port), "AID_WEB_TEST_CA": str(cert),
                    "AID_WEB_TEST_BAD_CA": str(bad_ca)}
        try:
            run_direct(sys.argv[1], sys.argv[2], settings)
            run_downloads(sys.argv[1], sys.argv[2], settings, root)
            if len(sys.argv) > 3:
                run_daemon(sys.argv[3], sys.argv[2], settings, search.server_port, cert, key)
        finally:
            for server in (search, pages):
                server.shutdown()
                server.server_close()
            for thread in threads:
                thread.join()


if __name__ == "__main__":
    main()
