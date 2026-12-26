#!/usr/bin/env python3
"""Exercise the real plugin ABI with a loopback-only mock Open-Meteo API."""
import concurrent.futures
import ctypes as C
import ctypes.util
import http.server
from http_compat import ThreadingHTTPServer
import json
import os
import shutil
import socket
import subprocess
import tempfile
from pathlib import Path
import sys
import threading
import time
import urllib.parse

REQUESTS = []
REQUEST_LOCK = threading.Lock()


def place(name, region, latitude, longitude, country="United States", code="US"):
    return dict(name=name, admin1=region, country=country, country_code=code,
                latitude=latitude, longitude=longitude)


class MockWeather(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        query = urllib.parse.parse_qs(url.query)
        with REQUEST_LOCK:
            REQUESTS.append((url.path, query))
        if url.path == "/v1/search":
            name = query["name"][0]
            if name == "Bad JSON":
                self.reply(200, b'{"results":[]}', suffix=b'invalid')
                return
            if name == "Rate limit":
                self.reply(429, {"error": True})
                return
            if name == "Oversized":
                self.reply(200, b' ' * (128 * 1024 + 1))
                return
            if name == "Slow":
                time.sleep(1.5)
                self.reply(200, {"results": []})
                return
            results = {
                "Weston": [place("Weston", "Florida", 26.1, -80.4),
                           place("Weston", "West Virginia", 39.04, -80.47)],
                "26452": [place("Weston", "West Virginia", 39.04, -80.47)],
                "02108": [place("Boston", "Massachusetts", 42.36, -71.06)],
                "St. John's": [place("St. John's", "Newfoundland and Labrador",
                                    47.56, -52.71, "Canada", "CA")],
                "Paris": [place("Paris", "Ile-de-France", 48.85, 2.35, "France", "FR")],
                "No data": [{"name": "No data", "latitude": None, "longitude": -1}],
            }.get(name, [])
            self.reply(200, {"results": results})
            return

        assert url.path == "/v1/forecast", url.path
        days = int(query["forecast_days"][0])
        metric = query["temperature_unit"][0] == "celsius"
        assert query["wind_speed_unit"][0] == ("kmh" if metric else "mph")
        assert query["timezone"][0] == "auto"
        latitude = float(query["latitude"][0])
        if latitude == 10:
            self.reply(200, {"current": {}, "daily": {}})
            return
        temperature = 10 if metric else 50
        current = dict(time="2026-12-22T14:00", temperature_2m=temperature,
                       apparent_temperature=temperature - 2,
                       relative_humidity_2m=70, weather_code=3,
                       wind_speed_10m=12, wind_direction_10m=270, wind_gusts_10m=20)
        if latitude == 11:
            current["temperature_2m"] = None
            current["weather_code"] = None
        daily = dict(time=[f"2026-12-{day + 22:02}" for day in range(days)],
                     temperature_2m_max=[temperature + 3] * days,
                     temperature_2m_min=[temperature - 5] * days,
                     precipitation_probability_max=[20] * days,
                     weather_code=[61] * days)
        if latitude == 11:
            daily["temperature_2m_max"] = [None]
            daily["precipitation_probability_max"] = []
        self.reply(200, dict(timezone="America/New_York", current=current, daily=daily))

    def reply(self, status, body, suffix=b""):
        if not isinstance(body, bytes):
            body = json.dumps(body).encode()
        body += suffix
        try:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass


class PluginIO(C.Structure):
    _fields_ = [
        ("struct_size", C.c_uint32), ("session_id", C.c_uint64),
        ("privileged", C.c_uint32), ("command", C.c_char_p),
        ("input", C.c_char_p), ("input_length", C.c_size_t),
        ("output", C.POINTER(C.c_char)), ("output_capacity", C.c_size_t),
        ("output_length", C.c_size_t), ("auth_generation", C.c_uint64),
    ]


EXECUTE = C.CFUNCTYPE(C.c_int, C.c_void_p, C.POINTER(PluginIO))
INITIALIZE = C.CFUNCTYPE(C.c_int, C.POINTER(C.c_void_p))
SHUTDOWN = C.CFUNCTYPE(None, C.c_void_p)


class Operation(C.Structure):
    _fields_ = [
        ("name", C.c_char_p), ("command", C.c_char_p),
        ("description", C.c_char_p), ("parameters_json", C.c_char_p),
        ("flags", C.c_uint32), ("execute", EXECUTE),
    ]


class Descriptor(C.Structure):
    _fields_ = [
        ("abi_version", C.c_uint32), ("struct_size", C.c_uint32),
        ("name", C.c_char_p), ("version", C.c_char_p), ("description", C.c_char_p),
        ("operations", C.POINTER(Operation)), ("operation_count", C.c_size_t),
        ("initialize", INITIALIZE), ("shutdown", SHUTDOWN),
    ]


def test_daemon(daemon_path, module_path, mock_port):
    """Verify registration, dispatch and response on the real daemon UDP path."""
    with tempfile.TemporaryDirectory(prefix="aid-weather-test-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(module_path, plugins / "weather.so")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        config = root / "aid.conf"
        config.write_text(f"""foreground=true
provider=GPT
model=test
provider_base_url=http://127.0.0.1:{mock_port}/v1
api_key=not-a-real-key
ai_retry_enabled=false
plugins_enabled=true
plugin_directory={plugins}
[listener:plain]
type=udp
bind=127.0.0.1
port={port}
encryption=false
""")
        environment = {key: value for key, value in os.environ.items()
                       if not key.startswith("AID_")}
        environment["AID_WEATHER_TEST_PORT"] = str(mock_port)
        with open(root / "daemon.log", "w+") as log:
            daemon = subprocess.Popen([str(Path(daemon_path).resolve()), "-c", str(config)],
                                      stdout=log, stderr=log, env=environment)
            try:
                deadline = time.monotonic() + 5
                while "session manager ready" not in (root / "daemon.log").read_text():
                    assert daemon.poll() is None, "daemon failed to start"
                    assert time.monotonic() < deadline, "daemon startup timeout"
                    time.sleep(0.05)
                with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
                    client.settimeout(5)
                    client.connect(("127.0.0.1", port))
                    for command, expected in [
                        ("/help", "/weather"),
                        ("/plugins", "weather"),
                        ("/weather Weston, WV", "Temperature: 50 F"),
                        ("/weather --metric --days 5 39,-80", "Temperature: 10 C"),
                        ("/weather Rate limit", "HTTP 429"),
                    ]:
                        client.send(command.encode())
                        response = client.recv(65535).decode()
                        assert expected in response, (command, response)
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
    print("Weather registration, /help and real daemon UDP dispatch: PASS")


def main():
    # The production module must not contain the test endpoint override.
    assert b"AID_WEATHER_TEST_PORT" not in Path(sys.argv[2]).read_bytes()
    server = ThreadingHTTPServer(("127.0.0.1", 0), MockWeather)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    os.environ["AID_WEATHER_TEST_PORT"] = str(server.server_port)
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    module = C.CDLL(str(Path(sys.argv[1]).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1
    assert descriptor.struct_size == C.sizeof(Descriptor)
    assert descriptor.name == b"weather"
    assert descriptor.operation_count == 1
    operation = descriptor.operations[0]
    assert operation.command == b"/weather" and operation.flags == 13
    assert json.loads(operation.parameters_json)["required"] == ["location"]
    state = C.c_void_p()
    assert descriptor.initialize(C.byref(state)) == 0

    def run(message, expected, success=True, capacity=8193):
        payload = message.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), 1, 0, b"/weather", payload,
                      len(payload), output, capacity, 0)
        result = operation.execute(state, C.byref(io))
        response = output.value.decode()
        assert io.output_length == len(output.value) < capacity
        assert (result == 0) == success, (message, result, response)
        assert expected in response, (message, expected, response)
        return response

    try:
        run("", "Usage:")
        run("--help", "--country")
        run("--days 0 Weston", "invalid arguments", False)
        run("--country U Weston", "invalid arguments", False)
        run("--blah Weston", "invalid arguments", False)
        run("91,-80", "invalid coordinates", False)
        run("1,-181", "invalid coordinates", False)
        run("X" * 161, "invalid arguments", False)
        run('{"location":"26452","days":0}', "invalid JSON arguments", False)
        run('{"location":"26452","extra":true}', "invalid JSON arguments", False)
        run('{"location":"26452"}oops', "invalid JSON arguments", False)
        assert not REQUESTS
        response = run('{"location":"26452","days":2,"metric":true}',
                       "Temperature: 10 C")
        assert "2026-12-23" in response and "2026-12-24" not in response
        response = run("Weston", "multiple matching", False)
        assert "Florida" in response and "West Virginia" in response
        assert REQUESTS[-1][0] == "/v1/search"
        response = run("Weston, WV", "Weather for Weston, West Virginia")
        assert "Temperature: 50 F" in response and "High 53 F" in response
        assert "2026-12-24" in response and "2026-12-25" not in response
        assert "Open-Meteo" in response and "GeoNames" in response
        assert REQUESTS[-2][1]["countryCode"] == ["US"]
        run("Weston, West Virginia", "Weather for Weston, West Virginia")
        run("26452", "Weather for Weston, West Virginia")
        run("02108", "Weather for Boston")
        assert REQUESTS[-2][1]["name"] == ["02108"]
        assert REQUESTS[-2][1]["countryCode"] == ["US"]
        run("--country CA St. John's", "Weather for St. John's")
        assert REQUESTS[-2][1]["name"] == ["St. John's"]
        assert REQUESTS[-2][1]["countryCode"] == ["CA"]
        run("--country FR Paris", "Weather for Paris")
        before = len(REQUESTS)
        response = run("--metric --days 7 -39.04,-80.47", "Temperature: 10 C")
        assert len(REQUESTS) == before + 1 and REQUESTS[-1][0] == "/v1/forecast"
        assert "2026-12-28" in response and "12 km/h" in response
        run("10,0", "no current conditions or forecast", False)
        response = run("11,0", "Temperature: N/A")
        assert "Unknown" in response and "High N/A" in response
        assert "Precipitation N/A" in response
        run("Nonexistent", "no matching place", False)
        run("No data", "no matching place", False)
        run("Bad JSON", "invalid JSON", False)
        run("Rate limit", "HTTP 429", False)
        run("Oversized", "size limit", False)
        started = time.monotonic()
        run("Slow", "request failed", False)
        assert time.monotonic() - started < 3
        run("39,-80", "output buffer too small", False, capacity=64)

        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as executor:
            results = list(executor.map(lambda index: run(
                f"--days 1 {index + 30},-80", "Temperature: 50 F"), range(12)))
            assert len(results) == 12
        print("Weather ABI, input validation, geocoding, forecast, limits and concurrent calls: PASS")
        if len(sys.argv) > 3:
            test_daemon(sys.argv[3], sys.argv[1], server.server_port)
    finally:
        descriptor.shutdown(state)
        curl.curl_global_cleanup()
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
