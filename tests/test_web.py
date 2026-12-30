#!/usr/bin/env python3
"""Offline SearXNG and Gemini fixtures; real ABI and daemon UDP dispatch."""
import concurrent.futures
import ctypes as C
import ctypes.util
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO

REQUESTS = []
ERRORS = []
AI_REQUESTS = []
LOCK = threading.Lock()


class FixtureServer(ThreadingHTTPServer):
    request_queue_size = 32


class MockAPI(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def reply(self, status, body):
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        try:
            parsed = urllib.parse.urlsplit(self.path)
            arguments = urllib.parse.parse_qs(parsed.query)
            assert parsed.path == "/search", parsed.path
            query = arguments.pop("q")[0]
            assert arguments == {"format": ["json"], "categories": ["general"], "safesearch": ["1"]}
            assert self.headers["User-Agent"].startswith("AID-web/0.3.0")
            with LOCK:
                REQUESTS.append(query)
            if query == "Rate":
                return self.reply(429, {})
            if query == "Denied":
                return self.reply(403, {})
            if query == "Redirect":
                self.send_response(302)
                self.send_header("Location", "http://127.0.0.1:{}/unexpected".format(self.server.server_port))
                self.end_headers()
                return
            if query == "Bad JSON":
                return self.reply(200, b'{"results":[]}junk')
            if query == "Oversized":
                return self.reply(200, b" " * (512 * 1024 + 1))
            if query == "Bad schema":
                return self.reply(200, {"results": {}})
            if query == "Empty":
                return self.reply(200, {"results": []})
            if query == "Unavailable":
                return self.reply(200, {"results": [], "unresponsive_engines": [["engine", "timeout"]]})
            if query.startswith("Slow"):
                time.sleep(1.5)
            if "public business phone address website" in query:
                return self.reply(200, {"results": [{
                    "title": "Fixture Funeral Home", "url": "https://example.org/business",
                    "content": "123 Example Street, Rosendale, NY. Phone 555-0100."}]})
            if query == "Many":
                return self.reply(200, {"results": [
                    {"title": "T" * 600, "url": "https://example.org/" + str(index) + "/" + "a" * 450,
                     "content": "é" * 1000} for index in range(24)]})
            return self.reply(200, {"results": [
                {"title": "Fixture " + query, "url": "https://example.org/one",
                 "content": "Search snippet \x1b[31m unsafe \u202e text"},
                {"title": "Duplicate", "url": "https://example.org/one", "content": "duplicate"},
                {"title": "Danger", "url": "file:///etc/passwd"},
                {"title": "Danger", "url": "https://user:pass@example.org/"},
                {"title": "Danger", "url": "https://example.org/\ncontrol"},
                {"title": "Danger", "url": "https://example.org/" + "x" * 512},
                {"title": "NUL\x00Hidden", "url": "https://example.org/nul"},
                {"title": "Second Café", "url": "https://example.org/two", "content": "More data"},
            ]})
        except Exception as error:
            ERRORS.append(repr(error))
            self.reply(500, {})

    def do_POST(self):
        try:
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            declarations = [item for group in body["tools"] for item in group["functionDeclarations"]]
            assert {item["name"] for item in declarations} == {"web", "business", "webopen", "webrequest"}
            assert next(item for item in declarations if item["name"] == "business")[
                "parametersJsonSchema"]["required"] == ["business", "location"]
            if len(body["contents"]) == 1:
                parts = [{"functionCall": {"name": "web", "id": "web-1",
                                           "args": {"query": "AI search"}}, "thoughtSignature": "search"}]
            elif len(body["contents"]) == 3:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["name"] == "web" and answer["id"] == "web-1"
                assert "https://example.org/one" in answer["response"]["output"]
                assert body["contents"][1]["parts"][0]["thoughtSignature"] == "search"
                parts = [{"functionCall": {"name": "business", "id": "biz-1",
                                           "args": {"business": "funeral homes", "location": "Rosendale, NY"}},
                          "thoughtSignature": "business"}]
            else:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["name"] == "business" and answer["id"] == "biz-1"
                assert "555-0100" in answer["response"]["output"]
                assert "https://example.org/business" in answer["response"]["output"]
                parts = [{"text": "Fixture web and business search succeeded."}]
            AI_REQUESTS.append(body)
            self.reply(200, {"candidates": [{"content": {"role": "model", "parts": parts}, "finishReason": "STOP"}]})
        except Exception as error:
            ERRORS.append(repr(error))
            self.reply(500, {})


def run_direct(module_path, port):
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    module = C.CDLL(str(Path(module_path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.name == b"web"
    assert descriptor.operation_count == 5
    assert [descriptor.operations[index].flags for index in range(3)] == [13, 13, 13]
    old_env = os.environ.copy()
    try:
        def start(settings, success=True):
            for key in list(os.environ):
                if key.startswith("AID_WEB_"):
                    del os.environ[key]
            os.environ.update(settings)
            state = C.c_void_p()
            result = descriptor.initialize(C.byref(state))
            assert (result == 0) == success
            return state

        def call(state, query, expected, success=True, session=1, command=0, capacity=8193):
            operation = descriptor.operations[command]
            payload = query.encode()
            output = C.create_string_buffer(capacity)
            io = PluginIO(C.sizeof(PluginIO), session, 0, operation.command, payload,
                          len(payload), output, capacity, 0)
            result = operation.execute(state, C.byref(io))
            response = output.value.decode("utf-8")
            assert io.output_length == len(output.value) < capacity
            assert (result == 0) == success and expected in response, (query, result, response)
            return response

        settings = {"AID_WEB_SEARXNG_URL": "http://127.0.0.1:{}/search".format(port),
                    "AID_WEB_ALLOW_HTTP": "1", "AID_WEB_MAX_RESULTS": "8",
                    "AID_WEB_REQUESTS_PER_MINUTE": "120", "AID_WEB_TIMEOUT": "1"}
        state = start({})
        try:
            call(state, "status", "not configured")
            call(state, "open 1", "page retrieval disabled", False)
            call(state, '{"result":1}', "page retrieval disabled", False, command=2)
            call(state, "test", "provider not configured", False)
            assert not REQUESTS
        finally:
            descriptor.shutdown(state)
        for override in ({"AID_WEB_ALLOW_HTTP": "0"}, {"AID_WEB_PROVIDER": "invalid"},
                         {"AID_WEB_MAX_RESULTS": "9"}, {"AID_WEB_TIMEOUT": "0"},
                         {"AID_WEB_FETCH_ENABLED": "yes"}, {"AID_WEB_FETCH_TIMEOUT": "31"},
                         {"AID_WEB_FETCH_MAX_BYTES": "2097153"}, {"AID_WEB_FETCH_MAX_TEXT": "511"},
                         {"AID_WEB_REQUESTS_PER_MINUTE": "0"},
                         {"AID_WEB_SEARXNG_URL": "file:///etc/passwd"},
                         {"AID_WEB_SEARXNG_URL": "https://user:pass@example.org/search"},
                         {"AID_WEB_SEARXNG_URL": "https://example.org/search?x=y"}):
            start(dict(settings, **override), False)

        state = start(settings)
        try:
            call(state, "--help", "/business")
            call(state, "status", "Provider: SearXNG")
            for invalid in ('{"query":""}', '{"query":"a","url":"https://evil.org"}',
                            '{"query":"a"}tail', '{"query":true}', "x" * 513, "bad\ninput"):
                call(state, invalid, "invalid arguments", False)
            call(state, "missing separator", "invalid arguments", False, command=1)
            assert not REQUESTS
            query = "C++ & AID?"
            output = call(state, query, "Fixture C++ & AID?")
            assert REQUESTS[-1] == query
            assert "Second Café" in output and "2. " in output and "3. " not in output
            assert "Duplicate" not in output and "Danger" not in output and "\x1b" not in output and "\u202e" not in output
            before = len(REQUESTS)
            call(state, "sources", "https://example.org/two")
            call(state, "show 2", "More data")
            call(state, "show 3", "not found", False)
            call(state, "show 1", "no recent results", False, session=2)
            assert len(REQUESTS) == before
            call(state, '{"query":"search JSON"}', "Fixture search JSON")
            call(state, "funeral homes | Rosendale, NY", "555-0100", command=1)
            assert REQUESTS[-1] == "funeral homes Rosendale, NY public business phone address website"
            call(state, '{"business":"restaurant","location":"Weston, WV"}', "Fixture Funeral Home", command=1)
            call(state, "sources", "example.org/business")
            for query, expected in (("Rate", "HTTP 429"), ("Denied", "HTTP 403"),
                                    ("Redirect", "HTTP 302"), ("Bad JSON", "invalid JSON"),
                                    ("Bad schema", "invalid search results"), ("Oversized", "512 KiB"),
                                    ("Unavailable", "did not respond"), ("Slow", "request failed")):
                call(state, query, expected, False)
            call(state, "sources", "no recent results", False)
            call(state, "Empty", "No usable results")
            call(state, "Many", "8. ")
            call(state, "Many", "More results omitted", capacity=1400)
            call(state, "Many", "output buffer too small", False, capacity=128)
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                outputs = list(pool.map(lambda number: call(state, "parallel " + str(number),
                                                            "Fixture parallel " + str(number),
                                                            session=number + 10), range(12)))
            assert len(outputs) == 12
            # Simultaneous calls beyond four slots must not add work.
            barrier = threading.Barrier(8)
            def slow(number):
                barrier.wait()
                operation = descriptor.operations[0]
                payload = ("Slow " + str(number)).encode()
                output = C.create_string_buffer(8193)
                io = PluginIO(C.sizeof(PluginIO), number + 100, 0, operation.command, payload,
                              len(payload), output, 8193, 0)
                assert operation.execute(state, C.byref(io)) != 0
                return output.value.decode()
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                results = list(pool.map(slow, range(8)))
            assert sum("slots busy" in result for result in results) == 4, results
            assert not ERRORS, ERRORS
        finally:
            descriptor.shutdown(state)

        state = start(dict(settings, AID_WEB_REQUESTS_PER_MINUTE="1"))
        try:
            call(state, "first", "Fixture first")
            before = len(REQUESTS)
            call(state, "second", "rate limit", False)
            assert len(REQUESTS) == before
        finally:
            descriptor.shutdown(state)
        print("Web config, strict JSON, result sanitizing, encoding, display bounds, session isolation, HTTP error/timeout/size/redirect, concurrency and rate limit: PASS")
    finally:
        os.environ.clear()
        os.environ.update(old_env)
        curl.curl_global_cleanup()


def run_daemon(daemon_path, module_path, port):
    with tempfile.TemporaryDirectory(prefix="aid-web-test-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(module_path, plugins / "web.so")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            udp_port = reserve.getsockname()[1]
        config = root / "aid.conf"
        config.write_text("""foreground=true
provider=gemini
model=test
provider_base_url=http://127.0.0.1:{port}/v1beta
api_key=fixture-key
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
""".format(port=port, plugins=plugins, udp_port=udp_port))
        env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
        env.update(AID_WEB_ALLOW_HTTP="1", AID_WEB_SEARXNG_URL="http://127.0.0.1:{}/search".format(port))
        with open(root / "daemon.log", "w+") as log:
            daemon = subprocess.Popen([str(Path(daemon_path).resolve()), "-c", str(config)],
                                      stdout=log, stderr=log, env=env)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in (root / "daemon.log").read_text():
                    assert daemon.poll() is None and time.monotonic() < deadline
                    time.sleep(.05)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(8)
                    client.connect(("127.0.0.1", udp_port))
                    for command, expected in [("/help", "/web"),
                                              ("/plugins", "web"),
                                              ("/web status", "SearXNG"),
                                              ("/web internet search", "Fixture internet search"),
                                              ("/web show 1", "https://example.org/one"),
                                              ("/business funeral homes | Rosendale, NY", "555-0100")]:
                        client.send(command.encode())
                        response = client.recv(65535).decode()
                        assert expected in response, (command, response)
                    assert not AI_REQUESTS
                    client.send(b"Search for public funeral homes in Rosendale and web sources.")
                    response = client.recv(65535).decode()
                    assert "Fixture web and business search succeeded." in response, (response, ERRORS)
                    assert len(AI_REQUESTS) == 3 and not ERRORS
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
    print("Web real UDP /help, manual commands, Gemini automatic web/business tool dispatch: PASS")


if __name__ == "__main__":
    server = FixtureServer(("127.0.0.1", 0), MockAPI)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        run_direct(sys.argv[1], server.server_port)
        if len(sys.argv) > 2:
            run_daemon(sys.argv[2], sys.argv[1], server.server_port)
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
