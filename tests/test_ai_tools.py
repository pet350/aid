#!/usr/bin/env python3
"""Mock Gemini + Open-Meteo end-to-end calls via the real daemon."""
import contextlib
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

from test_weather import MockWeather, REQUESTS, REQUEST_LOCK
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer

DAEMON = Path(sys.argv[1]).resolve()
WEATHER = Path(sys.argv[2]).resolve()
FIXTURE = Path(sys.argv[3]).resolve()
BODIES = []
ERRORS = []
REQUESTED = threading.Event()
CONTINUE = threading.Event()


def call(name="weather", args=None, identifier="fc-1", signature=None):
    if args is None:
        args = {"location": "26452"}
    part = dict(functionCall=dict(name=name, args=args, id=identifier))
    if signature is not None:
        part["thoughtSignature"] = signature
    return part


def content(parts):
    return {"candidates": [{"content": {"role": "model", "parts": parts},
                            "finishReason": "STOP"}]}


def visible(text):
    return content([{"text": "private reasoning", "thought": True},
                    {"text": text}, {"text": "!"}])


class MockGemini(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            BODIES.append(body)
            result = self.handle_body(body)
            payload = json.dumps(result).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            ERRORS.append(repr(error))
            self.send_error(500)

    def handle_body(self, body):
        messages = body["contents"]
        prompt = messages[0]["parts"][0]["text"].split("User request:\n")[-1]
        declared = [item["name"] for group in body.get("tools", [])
                    for item in group["functionDeclarations"]]
        if prompt in ("no auto tools", "disabled next request"):
            assert not declared, declared
            return visible("ordinary response")
        assert declared == ["weather"], declared
        schema = body["tools"][0]["functionDeclarations"][0]["parametersJsonSchema"]
        assert schema["required"] == ["location"]
        assert schema["additionalProperties"] is False
        assert schema["properties"]["days"]["maximum"] == 7
        if prompt == "ordinary chat":
            return visible("ordinary response")
        if len(messages) == 1:
            if prompt == "good weather":
                return content([{"text": "looking it up"}, call(signature="sig-A")])
            if prompt == "parallel weather":
                return content([call(signature="sig-P"),
                                call(args={"location": "39,-80", "metric": True, "days": 2},
                                     identifier="fc-2")])
            if prompt == "chain budget":
                return content([call(signature="chain-1")])
            if prompt == "too many":
                return content([call(identifier=f"fc-{index}") for index in range(5)])
            if prompt == "private tool":
                return content([call(name="privileged-tool", args={}, signature="sig-X")])
            if prompt == "legacy tool":
                return content([call(name="legacy-tool", args={})])
            if prompt == "bad schema":
                return content([call(name="bad-schema-tool", args={})])
            if prompt == "invalid arguments":
                return content([call(args={"location": "26452", "days": 100})])
            if prompt == "missing argument":
                return content([call(args={"days": 3})])
            if prompt == "unexpected argument":
                return content([call(args={"location": "26452", "command": "/enable"})])
            if prompt == "malformed call":
                return content([{"functionCall": {"args": {}}}])
            if prompt == "weather error":
                return content([call(args={"location": "Rate limit"})])
            if prompt == "disabled while waiting":
                REQUESTED.set()
                assert CONTINUE.wait(5)
                return content([call(signature="sig-D")])
            raise AssertionError(prompt)

        # Every prior model call must be followed by one user turn containing
        # matching ordered responses. The original metadata is replayed.
        for index in range(1, len(messages), 2):
            model, reply = messages[index:index+2]
            assert model["role"] == "model" and reply["role"] == "user"
            calls = [part["functionCall"] for part in model["parts"] if "functionCall" in part]
            results = [part["functionResponse"] for part in reply["parts"]]
            assert [item["id"] for item in results] == [item["id"] for item in calls]
            assert [item["name"] for item in results] == [item["name"] for item in calls]
        result = results[0]["response"]
        if prompt == "good weather":
            assert messages[1]["parts"][1]["thoughtSignature"] == "sig-A"
            assert "Temperature: 50 F" in result["output"]
            return visible("The weather is 50 F")
        if prompt == "parallel weather":
            assert messages[1]["parts"][0]["thoughtSignature"] == "sig-P"
            assert len(results) == 2
            assert "Temperature: 10 C" in results[1]["response"]["output"]
            return visible("Two forecasts")
        if prompt == "chain budget":
            count = (len(messages) - 1) // 2
            assert messages[2*count-1]["parts"][0]["thoughtSignature"] == f"chain-{count}"
            assert "output" in result
            if count == 4:
                assert body["toolConfig"]["functionCallingConfig"]["mode"] == "NONE"
                # Deliberately ignore NONE: daemon must reject attempt 5.
                return content([call(identifier="fc-5")])
            return content([call(identifier=f"fc-{count+1}", signature=f"chain-{count+1}")])
        if prompt in ("private tool", "legacy tool", "bad schema", "disabled while waiting"):
            assert "unavailable or unauthorized" in result["error"]
        elif prompt == "weather error":
            assert "HTTP 429" in result["error"]
        else:
            assert "Invalid AI tool arguments" in result["error"]
        return visible("Handled tool error")


@contextlib.contextmanager
def daemon(mock_port, weather_port, enabled=True, provider="gemini"):
    with tempfile.TemporaryDirectory(prefix="aid-tool-test-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(WEATHER, plugins / "weather.so")
        shutil.copyfile(FIXTURE, plugins / "fixture.so")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
            reserve.bind(("127.0.0.1", 0))
            port = reserve.getsockname()[1]
        password_hash = subprocess.check_output(
            [str(DAEMON.with_name("aid-keygen")), "--enable-password", "test-password"],
            universal_newlines=True).strip()
        config = root / "aid.conf"
        provider_path = "v1beta" if provider.lower() == "gemini" else "v1"
        config.write_text(f"""foreground=true
provider={provider}
model=test
provider_base_url=http://127.0.0.1:{mock_port}/{provider_path}
provider_endpoint=chat/completions
api_key=not-a-real-key
enable_password_hash={password_hash}
ai_retry_enabled=false
auto_chunk_enabled=false
plugins_enabled=true
ai_tools_enabled={'true' if enabled else 'false'}
plugin_directory={plugins}
[listener:plain]
type=udp
bind=127.0.0.1
port={port}
encryption=false
""")
        env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
        env["AID_WEATHER_TEST_PORT"] = str(weather_port)
        with open(root / "daemon.log", "w+") as log:
            process = subprocess.Popen([str(DAEMON), "-c", str(config)],
                                       stdout=log, stderr=log, env=env)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in (root / "daemon.log").read_text():
                    assert process.poll() is None and time.monotonic() < deadline
                    time.sleep(0.05)
                yield port
            finally:
                process.terminate()
                try:
                    process.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                log.seek(0)
                logs = log.read()
                if sys.exc_info()[0] or process.returncode:
                    print(logs)
                assert "FORBIDDEN_TOOL_EXECUTED" not in logs
            assert process.returncode == 0


def client(port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(10)
    sock.connect(("127.0.0.1", port))
    return sock


def request(sock, message, expected):
    sock.send(message.encode())
    reply = sock.recv(65535).decode()
    assert expected in reply, (message, expected, reply)
    assert "private reasoning" not in reply
    return reply


def weather_count():
    with REQUEST_LOCK:
        return len(REQUESTS)


def main():
    with ThreadingHTTPServer(("127.0.0.1", 0), MockGemini) as gemini, \
         ThreadingHTTPServer(("127.0.0.1", 0), MockWeather) as weather:
        for server in (gemini, weather):
            threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with daemon(gemini.server_port, weather.server_port, False) as port, client(port) as user:
                request(user, "no auto tools", "ordinary response!")
                before = len(BODIES)
                request(user, "/weather 26452", "Temperature: 50 F")
                assert len(BODIES) == before
            with daemon(gemini.server_port, weather.server_port) as port, \
                 client(port) as user, client(port) as admin:
                request(user, "/plugins", "AI tool dispatch: enabled")
                request(user, "ordinary chat", "ordinary response!")
                before = weather_count()
                request(user, "good weather", "The weather is 50 F!")
                assert weather_count() == before + 2
                before = weather_count()
                request(user, "parallel weather", "Two forecasts!")
                assert weather_count() == before + 3
                before = weather_count()
                request(user, "chain budget", "limit exceeded")
                assert weather_count() == before + 8
                before = weather_count()
                request(user, "too many", "limit exceeded")
                request(user, "malformed call", "malformed call")
                request(admin, "/enable test-password", "Privileged mode enabled")
                request(admin, "private tool", "Handled tool error!")
                for prompt in ("legacy tool", "bad schema", "invalid arguments",
                               "missing argument", "unexpected argument"):
                    request(user, prompt, "Handled tool error!")
                assert weather_count() == before
                request(user, "weather error", "Handled tool error!")
                before = weather_count()
                user.send(b"disabled while waiting")
                assert REQUESTED.wait(5)
                request(admin, "/plugins disable weather", "disabled")
                CONTINUE.set()
                assert b"Handled tool error!" in user.recv(65535)
                assert weather_count() == before
                request(user, "disabled next request", "ordinary response!")
                request(user, "/weather 26452", "disabled")
                request(admin, "/plugins enable weather", "enabled")
                request(user, "/weather 26452", "Temperature: 50 F")
            assert not ERRORS, ERRORS
            print("AI tool declarations, Gemini calls/IDs/signatures, parallel/sequential calls, limits, errors, privilege, disable race and manual fallback: PASS")
        finally:
            CONTINUE.set()
            gemini.shutdown()
            weather.shutdown()


if __name__ == "__main__":
    main()
