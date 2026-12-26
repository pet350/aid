#!/usr/bin/env python3
"""Test the actual maps ABI and daemon with loopback-only HeiGIT/Gemini fixtures."""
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
LOCK = threading.Lock()


def feature(label, latitude, longitude):
    name, _, state = label.partition(", ")
    return {"properties": {"name": name, "state": state, "country": "United States"},
            "geometry": {"coordinates": [longitude, latitude]}}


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
            assert self.headers["Authorization"] == "fixture-key"
            url = urllib.parse.urlsplit(self.path)
            assert url.path == "/photon/v1/api"
            query = urllib.parse.parse_qs(url.query)
            name = query["q"][0]
            assert query["limit"] == ["3"] and "api_key" not in query
            with LOCK:
                REQUESTS.append(("geo", name))
            if name == "Rate limit":
                return self.reply(429, {})
            if name == "Denied":
                return self.reply(403, {})
            if name == "Bad JSON":
                return self.reply(200, b'{"features":[]}trailing')
            if name == "Oversized":
                return self.reply(200, b" " * (512 * 1024 + 1))
            if name == "Slow":
                time.sleep(1.5)
                return self.reply(200, {})
            results = {
                "Weston, WV": [feature("Weston, West Virginia", 39.04, -80.47)],
                "Rosendale, NY": [feature("Rosendale, New York", 41.84, -74.08)],
                "A & B": [feature("A & B", 30, 40)],
                "Springfield": [feature("Springfield, IL", 39.8, -89.6),
                                feature("Springfield, MO", 37.2, -93.3)],
                "Bad location": [feature("Invalid", 100, 20)],
            }.get(name, [])
            self.reply(200, {"features": results})
        except Exception as error:
            ERRORS.append(repr(error))
            print("Mock API error:", repr(error), flush=True)
            self.reply(500, {})

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path.startswith("/v1beta/models/test:generateContent?key="):
                return self.gemini(body)
            assert self.headers["Authorization"] == "fixture-key"
            assert self.path.startswith("/openrouteservice/v2/directions/")
            assert body["geometry"] is False and body["instructions"] is True
            assert len(body["coordinates"]) == 2
            with LOCK:
                REQUESTS.append((self.path, body["coordinates"]))
            if body["coordinates"][0][1] == 10:
                return self.reply(200, {"routes": []})
            steps = [{"instruction": "Continue on Main Street", "distance": 300}] * 15
            self.reply(200, {"routes": [{"summary": {"distance": 160934.4, "duration": 7200},
                                        "segments": [{"steps": steps}]}]})
        except Exception as error:
            ERRORS.append(repr(error))
            print("Mock API error:", repr(error), flush=True)
            self.reply(500, {})

    def gemini(self, body):
        declarations = [item for group in body.get("tools", [])
                        for item in group["functionDeclarations"]]
        assert [item["name"] for item in declarations] == ["maps"], declarations
        schema = declarations[0]["parametersJsonSchema"]
        assert schema["required"] == ["origin", "destination"]
        if len(body["contents"]) == 1:
            parts = [{"functionCall": {"name": "maps", "id": "route-1",
                                      "args": {"origin": "Weston, WV",
                                               "destination": "Rosendale, NY", "mode": "drive"}},
                      "thoughtSignature": "fixture-signature"}]
        else:
            assert body["contents"][1]["parts"][0]["thoughtSignature"] == "fixture-signature"
            result = body["contents"][-1]["parts"][0]["functionResponse"]
            assert result["id"] == "route-1" and result["name"] == "maps"
            assert "100.0 mi" in result["response"]["output"], result
            parts = [{"text": "Fixture route: 100.0 miles."}]
        self.reply(200, {"candidates": [{"content": {"role": "model", "parts": parts},
                                        "finishReason": "STOP"}]})


def test_daemon(daemon_path, module_path, port):
    with tempfile.TemporaryDirectory(prefix="aid-maps-test-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(module_path, plugins / "maps.so")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            udp_port = reserve.getsockname()[1]
        config = root / "aid.conf"
        config.write_text(f"""foreground=true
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
""")
        env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
        env.update(AID_MAPS_API_KEY="fixture-key", AID_MAPS_TEST_PORT=str(port))
        with open(root / "daemon.log", "w+") as log:
            daemon = subprocess.Popen([str(Path(daemon_path).resolve()), "-c", str(config)],
                                      stdout=log, stderr=log, env=env)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in (root / "daemon.log").read_text():
                    assert daemon.poll() is None, "daemon startup failed"
                    assert time.monotonic() < deadline
                    time.sleep(0.05)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(8)
                    client.connect(("127.0.0.1", udp_port))
                    for prompt, expected in [("/help", "/maps"),
                                             ("/plugins", "maps"),
                                             ("/maps Weston, WV to Rosendale, NY", "100.0 mi"),
                                             ("Get the distance between the two towns", "Fixture route: 100.0 miles")]:
                        client.send(prompt.encode())
                        response = client.recv(65535).decode()
                        assert expected in response, (prompt, response)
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
    print("Maps /help, real UDP dispatch and Gemini automatic route call: PASS")


def main():
    assert b"AID_MAPS_TEST_PORT" not in Path(sys.argv[2]).read_bytes()
    server = ThreadingHTTPServer(("127.0.0.1", 0), MockAPI)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    os.environ["AID_MAPS_TEST_PORT"] = str(server.server_port)
    os.environ.pop("AID_MAPS_API_KEY", None)
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    module = C.CDLL(str(Path(sys.argv[1]).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.name == b"maps"
    operation = descriptor.operations[0]
    assert operation.command == b"/maps" and operation.flags == 13
    assert json.loads(operation.parameters_json)["required"] == ["origin", "destination"]
    state = C.c_void_p()
    assert descriptor.initialize(C.byref(state)) == 0

    def run(message, expected, success=True, capacity=8193):
        payload = message.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), 1, 0, b"/maps", payload, len(payload), output, capacity, 0)
        result = operation.execute(state, C.byref(io))
        text = output.value.decode()
        assert io.output_length == len(output.value) < capacity
        assert (result == 0) == success, (message, result, text)
        assert expected in text, (message, expected, text)
        return text

    try:
        run("--help", "Usage:")
        run("Weston, WV to Rosendale, NY", "AID_MAPS_API_KEY", False)
        descriptor.shutdown(state)
        state = C.c_void_p()
        os.environ["AID_MAPS_API_KEY"] = "fixture-key"
        assert descriptor.initialize(C.byref(state)) == 0
        for invalid in ("Weston", "--bad A to B", "A to B to C", "A to ",
                        '{"origin":"A"}', '{"origin":"A","destination":"B","mode":"car"}',
                        '{"origin":"A","destination":"B","extra":1}', '{"origin":"A","destination":"B"}oops',
                        "X" * 201 + " to B"):
            run(invalid, "invalid arguments", False)
        run("91,0 to 20,20", "out of range", False)
        assert not REQUESTS
        result = run("Weston, WV to Rosendale, NY", "100.0 mi")
        assert "2 h 0 min" in result and "3 additional" in result and "OpenStreetMap" in result
        assert REQUESTS[-1][1] == [[-80.47, 39.04], [-74.08, 41.84]]
        before = len(REQUESTS)
        run("--metric --walk 39,-80 to 40,-81", "160.9 km")
        assert len(REQUESTS) == before + 1 and "foot-walking" in REQUESTS[-1][0]
        run('{"origin":"A & B","destination":"Rosendale, NY","mode":"bike"}', "cycling-regular")
        assert ("geo", "A & B") in REQUESTS
        before = len(REQUESTS)
        run("Springfield to Rosendale, NY", "ambiguous", False)
        assert len(REQUESTS) == before + 1
        for name, error in [("Bad location", "no usable location"), ("Missing", "no usable location"),
                            ("Rate limit", "HTTP 429"), ("Denied", "HTTP 403"),
                            ("Bad JSON", "invalid JSON"), ("Oversized", "size limit"),
                            ("Slow", "request failed")]:
            run(name + " to Rosendale, NY", error, False)
        run("10,0 to 20,20", "no usable route", False)
        run("39,-80 to 40,-81", "output buffer too small", False, capacity=64)
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
            list(executor.map(lambda index: run(f"{index + 30},-80 to 40,-81", "100.0 mi"), range(12)))
        print("Maps ABI, geocoding, coordinate order, routing, input/output bounds and concurrency: PASS")
        if len(sys.argv) > 3:
            test_daemon(sys.argv[3], sys.argv[1], server.server_port)
        assert not ERRORS, ERRORS
    finally:
        if state.value:
            descriptor.shutdown(state)
        curl.curl_global_cleanup()
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
