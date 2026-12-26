#!/usr/bin/env python3
"""Scientific calculator ABI, concurrency, bounds and actual UDP/tool dispatch."""
import concurrent.futures
import ctypes as C
import json
import math
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO


def direct_tests(module_path):
    module = C.CDLL(str(Path(module_path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.name == b"calculator"
    assert descriptor.operation_count == 2 and not descriptor.initialize
    operations = {entry.command.decode(): entry for entry in
                  descriptor.operations[:descriptor.operation_count]}
    assert set(operations) == {"/calc", "/convert"}
    for command, operation in operations.items():
        assert operation.flags == 13, command
        assert json.loads(operation.parameters_json)["required"] == (
            ["expression"] if command == "/calc" else ["expression", "from", "to"])

    def run(payload, command="/calc", success=True, capacity=8193):
        if isinstance(payload, dict):
            payload = json.dumps(payload)
        payload = payload.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), 1, 0, command.encode(), payload,
                      len(payload), output, capacity, 0)
        result = operations[command].execute(None, C.byref(io))
        response = output.value.decode()
        assert io.output_length == len(output.value) < capacity
        assert (result == 0) == success, (payload[:80], result, response)
        return response

    def number(expression, expected, command="/calc", unit=None):
        response = run(expression, command)
        assert response.startswith("Result: "), response
        fields = response.split()
        assert len(fields) == (3 if unit else 2), response
        assert not unit or fields[2] == unit, response
        assert math.isclose(float(fields[1]), expected, rel_tol=1e-13,
                            abs_tol=1e-13), (expression, expected, response)

    assert "Usage:" in run("--help")
    assert "Frequency:" in run("--help", "/convert")
    for expression, expected in [
            ("2+3*4", 14), ("(2+3)*4", 20), ("-2^2", -4), ("2^-2", .25),
            ("2^3^2", 512), ("2^3!", 64), ("(-2)^3", -8), ("2--3", 5),
            (".5+1e-3", .501), ("12.", 12), ("10%3", 1), ("-10%3", -1),
            ("sqrt(3^2+4^2)", 5), ("cbrt(-27)", -3), ("abs(-3)", 3),
            ("sin(rad(30))", .5), ("deg(asin(0.5))", 30), ("cos(pi)", -1),
            ("tau/(2*pi)", 1), ("phi^2-phi", 1), ("ln(e)", 1),
            ("log(1000)", 3), ("logbase(81,3)", 4), ("log2(1024)", 10),
            ("exp2(8)", 256), ("hypot(3,4)", 5), ("atan2(1,0)", math.pi / 2),
            ("sinh(0)+cosh(0)+tanh(0)", 1), ("erf(0)", 0),
            ("floor(2.9)+ceil(2.1)+round(2.5)+trunc(-2.9)", 6),
            ("0!", 1), ("fact(10)", 3628800), ("5!", 120),
            ("comb(52,5)", 2598960), ("perm(10,3)", 720),
            ("comb(10,0)", 1), ("comb(15,14)", 15),
            ("gcd(48,18)", 6), ("lcm(21,6)", 42), ("lcm(0,0)", 0),
            ("max(2,min(5,3))", 3), ("clamp(12,0,10)", 10), ("fma(2,3,4)", 10),
            ("1/(2+3)", .2), ("0.1+0.2", .3), ("-0", 0),
            ({"expression": "pow(2,20)"}, 1048576)]:
        number(expression, expected)
    for expression in [
            "1/0", "1%0", "sqrt(-1)", "ln(0)", "logbase(1,1)", "0^-1",
            "exp(1000000)", "1e99999", "1e-", "0x10", "(-1)!", "2.5!",
            "fact(10001)", "comb(5,6)", "perm(4,2.5)", "gcd(-1,2)",
            "lcm(1000000000001,2)", "clamp(0,2,1)", "min(1,2,3)", "sin()",
            "sin(1,2)", "pi(2)", "foo", "system(1)", "2pi", "1 2", "1;2",
            "1+", "(1+2", "NaN", "inf", "1\x00+2",
            "("*100 + "1" + ")"*100, "-"*100 + "1", "1^"*100+"1",
            "1+"*2048 + "1", "1"*16385, '{"expression":"1"}junk',
            '{"expression":"1","other":0}', '{"expression":1}', '{}',
            '{"expression":"1\\u0000+2"}']:
        assert run(expression, success=False).startswith("Calculator:")
    assert "nesting limit" in run("("*100+"1"+")"*100, success=False)
    assert "work limit" in run("+".join(["comb(500,250)/comb(500,250)"] * 101),
                               success=False)
    assert run("1234567890", success=False, capacity=5) == ""

    for expression, expected, unit in [
            ("100 km to mi", 100000 / 1609.344, "mi"),
            ("5280 ft mi", 1, "mi"),
            ("(5 + 3) GiB to MiB", 8192, "MiB"),
            ("1 GB to MB", 1000, "MB"), ("8 bit to B", 1, "B"),
            ("60 mph to m/s", 26.8224, "m/s"), ("1 gal to L", 3.785411784, "L"),
            ("1000 W to hp", 1000 / 745.69987158227022, "hp"),
            ("1 kWh to J", 3600000, "J"), ("1 acre to ft2", 43560, "ft2"),
            ("1 atm to kPa", 101.325, "kPa"), ("1 day to h", 24, "h"),
            ("1000 MHz to GHz", 1, "GHz"), ("180 deg to rad", math.pi, "rad"),
            ("1 kg to g", 1000, "g"), ("32 F to C", 0, "C"),
            ("100 C to F", 212, "F"), ("-40 F to C", -40, "C"),
            ("-459.67 F to K", 0, "K"), ("-273.15 C to K", 0, "K"),
            ({"expression": "2^10", "from": "MiB", "to": "GiB"}, 1, "GiB")]:
        number(expression, expected, "/convert", unit)
    for expression in ["1 km to kg", "1 GB to gb", "1", "1 m to", "1 to m",
                       "-1 K to K", "-460 F to C", "-274 C to K",
                       '{"expression":"1","from":"m"}',
                       '{"expression":"1","from":"m","to":"s"}',
                       '{"expression":"1","from":1,"to":"m"}',
                       '{"expression":"1","from":"m","to":"m","extra":1}']:
        assert run(expression, "/convert", False).startswith("Calculator:")

    def parallel(index):
        number("sqrt({0}^2)+sin(rad(30))".format(index), index + .5)
        number("{0} GiB to MiB".format(index), index * 1024, "/convert", "MiB")
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(parallel, range(1, 401)))
    print("Calculator scientific math, conversions, rejection, bounds and 800 concurrent calls: PASS")


class MockGemini(BaseHTTPRequestHandler):
    errors = []
    requests = 0

    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            declarations = [item for group in body["tools"]
                            for item in group["functionDeclarations"]]
            assert {item["name"] for item in declarations} == {"calc", "convert"}, declarations
            assert len(declarations) == 2
            if len(body["contents"]) == 1:
                parts = [
                    {"functionCall": {"name": "calc", "id": "math-1",
                                      "args": {"expression": "comb(52,5)"}},
                     "thoughtSignature": "fixture-signature"},
                    {"functionCall": {"name": "convert", "id": "unit-1",
                                      "args": {"expression": "4", "from": "GiB", "to": "MiB"}}}
                ]
            else:
                assert body["contents"][1]["parts"][0]["thoughtSignature"] == "fixture-signature"
                replies = {part["functionResponse"]["id"]: part["functionResponse"]
                           for part in body["contents"][-1]["parts"]}
                assert replies["math-1"]["name"] == "calc"
                assert replies["unit-1"]["name"] == "convert"
                assert replies["math-1"]["response"]["output"] == "Result: 2598960", replies
                assert replies["unit-1"]["response"]["output"] == "Result: 4096 MiB", replies
                parts = [{"text": "Fixture math and conversion succeeded."}]
            answer = {"candidates": [{"content": {"role": "model", "parts": parts},
                                       "finishReason": "STOP"}]}
            self.__class__.requests += 1
            status = 200
        except Exception as error:
            self.__class__.errors.append(repr(error))
            answer = {"error": "fixture validation failed"}
            status = 500
        payload = json.dumps(answer).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def daemon_tests(daemon_path, module_path):
    server = ThreadingHTTPServer(("127.0.0.1", 0), MockGemini)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="aid-calculator-test-") as directory:
            root = Path(directory)
            plugins = root / "plugins"
            plugins.mkdir(mode=0o700)
            shutil.copyfile(module_path, plugins / "calculator.so")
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
                        for prompt, expected in [
                                ("/help", "/calc"),
                                ("/plugins info calculator", "Operations: 2"),
                                ("/calc 2^10", "Result: 1024"),
                                ("/convert 1 GiB to MiB", "Result: 1024 MiB"),
                                ("/calc 1/0", "division or remainder by zero")]:
                            client.send(prompt.encode())
                            response = client.recv(65535).decode()
                            assert expected in response, (prompt, response)
                        assert MockGemini.requests == 0, "manual calculator contacted the provider"
                        client.send(b"Calculate poker combinations and convert four GiB")
                        response = client.recv(65535).decode()
                        assert "Fixture math and conversion succeeded." in response, response
                        assert MockGemini.requests == 2 and not MockGemini.errors, MockGemini.errors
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
        print("Calculator real UDP /help and manual commands (no provider), Gemini multi-tool dispatch: PASS")
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join()


if __name__ == "__main__":
    direct_tests(sys.argv[1])
    if len(sys.argv) > 2:
        daemon_tests(sys.argv[2], sys.argv[1])
