#!/usr/bin/env python3
"""Offline loopback fixtures for online recipe sources and real AID dispatch."""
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
import uuid
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO

REQUESTS = []
ERRORS = []
LOCK = threading.Lock()
GEMINI_REQUESTS = []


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
            assert "AID-recipes/0.3.0" in self.headers["User-Agent"]
            assert "github.com/pet350/aid" in self.headers["User-Agent"]
            address = urllib.parse.urlsplit(self.path)
            arguments = urllib.parse.parse_qs(address.query, keep_blank_values=True)
            if address.path == "/api/json/v1/fixture-key/lookup.php":
                assert set(arguments) == {"i"}
                meal_id = arguments["i"][0]
                with LOCK:
                    REQUESTS.append(("mealdb-detail", meal_id))
                return self.reply(200, {"meals": [{"idMeal": meal_id, "strMeal": "Fixture Beef Stew",
                    "strIngredient1": "beef", "strMeasure1": "1 lb", "strIngredient2": "carrots",
                    "strMeasure2": "2 cups", "strInstructions": "Brown beef.\nSimmer with carrots.",
                    "strSource": "https://untrusted.example/"}]})
            if address.path == "/w/api.php" and arguments.get("prop") == ["extracts"]:
                page_id = int(arguments["pageids"][0])
                with LOCK:
                    REQUESTS.append(("wikibooks-detail", str(page_id)))
                if page_id == 200:
                    return self.reply(200, {"error": {"code": "unknown_prop"}})
                return self.reply(200, {"query": {"pages": [{"pageid": page_id, "ns": 102,
                    "extract": "Ingredients: rice.\nMethod: Cook rice."}]}})
            if address.path == "/w/api.php" and arguments.get("prop") == ["revisions"]:
                assert arguments["rvslots"] == ["main"] and arguments["rvprop"] == ["content"]
                page_id = int(arguments["pageids"][0])
                with LOCK:
                    REQUESTS.append(("wikibooks-source", str(page_id)))
                return self.reply(200, {"query": {"pages": [{"pageid": page_id, "ns": 102,
                    "revisions": [{"slots": {"main": {"content": "==Ingredients==\n* Rice"}}}]}]}})
            if address.path == "/w/api.php":
                source = "wikibooks"
                query = arguments.pop("srsearch")[0]
                assert arguments == {"action": ["query"], "list": ["search"],
                                     "format": ["json"], "srnamespace": ["102"],
                                     "srlimit": ["5"], "srprop": [""]}
            else:
                source = "mealdb"
                assert address.path == "/api/json/v1/fixture-key/search.php"
                assert set(arguments) == {"s"}
                query = arguments["s"][0]
            with LOCK:
                REQUESTS.append((source, query))
            if query == "Rate limit" or (query == "Partial" and source == "mealdb"):
                return self.reply(429, {})
            if query == "Denied":
                return self.reply(403, {})
            if query == "Redirect":
                self.send_response(302)
                self.send_header("Location", "http://127.0.0.1:{}/unexpected".format(self.server.server_port))
                self.end_headers()
                return
            if query == "Bad JSON":
                return self.reply(200, b'{"meals":[]}junk')
            if query == "Oversized":
                return self.reply(200, b" " * (256 * 1024 + 1))
            if query == "Slow":
                time.sleep(1.5)
                return self.reply(200, {})
            if query == "Bad schema":
                return self.reply(200, {"error": {"code": "fixture"}})
            if source == "wikibooks":
                rows = [] if query == "No matches" else [
                    {"ns": 0, "title": "Cookbook:Outside namespace", "pageid": 100},
                    {"ns": 102, "title": "Cookbook:Unsafe\x1b[31m", "pageid": 101},
                    {"ns": 102, "title": "Cookbook:Invalid ID", "pageid": -1},
                    {"ns": 102, "title": "Cookbook:Beef Stew", "pageid": 12345}
                ]
                if query == "Many":
                    rows = [{"ns": 102, "title": "Cookbook:Stew " + str(index),
                             "pageid": 200 + index} for index in range(15)]
                return self.reply(200, {"query": {"search": rows}})
            meals = None if query == "No matches" else [
                {"idMeal": "https://untrusted.example", "strMeal": "Bad URL"},
                {"idMeal": "123\x00ignored", "strMeal": "Embedded NUL"},
                {"idMeal": "100", "strMeal": "Unsafe\nTitle"},
                {"idMeal": "52772", "strMeal": "Fixture Beef Stew",
                 "strInstructions": "NOT INCLUDED", "strSource": "https://untrusted.example/"}
            ]
            if query == "Many":
                meals = [{"idMeal": str(1000+index), "strMeal": "Stew " + str(index)}
                         for index in range(20)]
            return self.reply(200, {"meals": meals})
        except Exception as error:
            ERRORS.append(repr(error))
            self.reply(500, {})

    def do_POST(self):
        try:
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            declarations = [item for group in body["tools"] for item in group["functionDeclarations"]]
            assert {item["name"] for item in declarations} == {"recipes", "recipe", "recipeweb", "recipeshow"}
            declaration = next(item for item in declarations if item["name"] == "recipeweb")
            schema = declaration["parametersJsonSchema"]
            assert schema["required"] == ["query"]
            assert schema["properties"]["source"]["maxLength"] == 9
            if len(body["contents"]) == 1:
                parts = [{"functionCall": {"name": "recipeweb", "id": "web-1",
                                           "args": {"query": "beef stew", "source": "all"}},
                          "thoughtSignature": "web-signature"}]
            elif len(body["contents"]) == 3:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["name"] == "recipeweb" and answer["id"] == "web-1", answer
                assert body["contents"][1]["parts"][0]["thoughtSignature"] == "web-signature"
                output = answer["response"]["output"]
                assert "https://en.wikibooks.org/?curid=12345" in output
                assert "https://www.themealdb.com/meal/52772" in output
                assert "- 2. Fixture Beef Stew" in output
                parts = [{"functionCall": {"name": "recipeshow", "id": "show-1",
                                           "args": {"selection": "2"}},
                          "thoughtSignature": "show-signature"}]
            else:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["name"] == "recipeshow" and answer["id"] == "show-1", answer
                assert "1 lb beef" in answer["response"]["output"] and "Simmer with carrots" in answer["response"]["output"]
                assert body["contents"][3]["parts"][0]["thoughtSignature"] == "show-signature"
                parts = [{"text": "Fixture online recipe search succeeded."}]
            GEMINI_REQUESTS.append(body)
            self.reply(200, {"candidates": [{"content": {"role": "model", "parts": parts},
                                            "finishReason": "STOP"}]})
        except Exception as error:
            ERRORS.append(repr(error))
            self.reply(500, {})


def direct_tests(module_path, port):
    curl = C.CDLL(ctypes.util.find_library("curl"))
    assert curl.curl_global_init(C.c_long(3)) == 0
    module = C.CDLL(str(Path(module_path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.version == b"0.3.0" and descriptor.operation_count == 4
    operations = {operation.command.decode(): operation for operation in
                  descriptor.operations[:descriptor.operation_count]}

    def start(online=True, wiki=True, key="fixture-key", bookmark_file=None):
        for name in ("AID_RECIPES_FILE", "AID_RECIPES_MEALDB_KEY", "AID_RECIPES_BOOKMARK_FILE"):
            os.environ.pop(name, None)
        os.environ["AID_RECIPES_ONLINE"] = "true" if online else "false"
        os.environ["AID_RECIPES_WIKIBOOKS"] = "true" if wiki else "false"
        os.environ["AID_RECIPES_TEST_PORT"] = str(port)
        if key is not None:
            os.environ["AID_RECIPES_MEALDB_KEY"] = key
        if bookmark_file is not None:
            os.environ["AID_RECIPES_BOOKMARK_FILE"] = str(bookmark_file)
        state = C.c_void_p()
        assert descriptor.initialize(C.byref(state)) == 0 and state
        return state

    def run(state, command, message, success=True, capacity=8193, session=1, privileged=0):
        if isinstance(message, dict):
            message = json.dumps(message)
        payload = message.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), session, privileged, command.encode(), payload,
                      len(payload), output, capacity, 0)
        result = operations[command].execute(state, C.byref(io))
        response = output.value.decode()
        assert io.output_length == len(output.value) < capacity
        assert (result == 0) == success, (message, result, response)
        return response

    original_env = dict(os.environ)
    try:
        state = start(online=False)
        try:
            assert "disabled" in run(state, "/recipeweb", "beef stew", False)
            assert "Online search: disabled" in run(state, "/recipes", "sources")
            assert "chicken-rice-skillet" in run(state, "/recipes", "chicken")
            assert not REQUESTS
        finally:
            descriptor.shutdown(state)

        state = start()
        try:
            result = run(state, "/recipes", "status")
            assert "Online search: enabled" in result and "configured key" in result
            assert "fixture-key" not in result
            assert "Usage:" in run(state, "/recipes", "online --help")
            result = run(state, "/recipes", "online beef stew")
            assert "https://en.wikibooks.org/?curid=12345" in result
            assert "https://www.themealdb.com/meal/52772" in result
            assert "NOT INCLUDED" not in result and "untrusted.example" not in result
            assert "Outside namespace" not in result and "Unsafe" not in result
            assert "Embedded NUL" not in result
            assert "- 1. Cookbook:Beef Stew" in result and "- 2. Fixture Beef Stew" in result
            assert "Cook rice" in run(state, "/recipes", "show 1")
            detail = run(state, "/recipeshow", {"selection": "2"})
            assert "1 lb beef" in detail and "Simmer with carrots" in detail
            assert "Servings: not reported" in detail and "untrusted.example" not in detail
            assert "no such result" in run(state, "/recipes", "show 2", False, session=91)
            assert "scaling online recipes is not supported" in run(state, "/recipes", "show 2 --servings 6", False)
            assert "privileged" in run(state, "/recipes", "bookmark 2", False)
            assert "storage disabled" in run(state, "/recipes", "bookmark 2", False, privileged=1)
            result = run(state, "/recipeweb", {"query": "A & B?x=#", "source": "mealdb"})
            assert "TheMealDB:" in result and "Wikibooks" not in result
            assert REQUESTS[-1] == ("mealdb", "A & B?x=#")
            result = run(state, "/recipes", "online --source wikibooks No matches")
            assert "No matching" in result and "TheMealDB" not in result
            assert "No matching" in run(state, "/recipeweb", {"query": "No matches", "source": "mealdb"})
            assert "no such result" in run(state, "/recipes", "show 1", False)
            assert run(state, "/recipeweb", "Many").count("\n- ") == 10
            fallback = run(state, "/recipes", "show 1")
            assert "source markup" in fallback and "==Ingredients==" in fallback
            assert REQUESTS[-1] == ("wikibooks-source", "200")
            result = run(state, "/recipeweb", "Partial")
            assert "Partial results" in result and "HTTP 429" in result
            for query, expected in [("Rate limit", "HTTP 429"), ("Denied", "HTTP 403"),
                                    ("Bad JSON", "invalid JSON"), ("Oversized", "size limit"),
                                    ("Slow", "Timeout"), ("Bad schema", "unexpected"),
                                    ("Redirect", "HTTP 302")]:
                result = run(state, "/recipeweb", {"query": query, "source": "mealdb"}, False)
                assert expected.lower() in result.lower(), (query, result)
            count = len(REQUESTS)
            for message in ["--source unknown stew", "--source mealdb", "--bogus x", "x"*161,
                            "a\x1bb", "a\x00b", {"source": "mealdb"}, {"query": ""},
                            {"query": "stew", "source": "http://evil"}, {"query": "x", "url": "x"},
                            '{"query":"x"}garbage', '{"query":"a\\u0000b"}']:
                assert "Recipes:" in run(state, "/recipeweb", message, False)
            assert len(REQUESTS) == count
            assert run(state, "/recipeweb", "beef stew", False, capacity=5) == ""
            # The enabled configuration is a startup snapshot.
            os.environ["AID_RECIPES_ONLINE"] = "false"
            os.environ["AID_RECIPES_MEALDB_KEY"] = "changed"
            assert "TheMealDB:" in run(state, "/recipeweb", "beef stew")
            def parallel(index):
                result = run(state, "/recipeweb", {"query": "stew {}".format(index), "source": "mealdb"})
                assert "fixture" in result.lower()
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                list(pool.map(parallel, range(40)))
        finally:
            descriptor.shutdown(state)

        for wiki, key in [(False, None), (False, "../invalid"), (True, None)]:
            state = start(wiki=wiki, key=key)
            try:
                assert "disabled" in run(state, "/recipeweb", "--source mealdb stew", False)
                assert "key not configured" in run(state, "/recipes", "sources")
                if not wiki:
                    assert "No selected" in run(state, "/recipeweb", "stew", False)
                else:
                    assert "Cookbook:Beef Stew" in run(state, "/recipeweb", "stew")
            finally:
                descriptor.shutdown(state)
        with tempfile.TemporaryDirectory(prefix="aid-bookmarks-") as directory:
            path = Path(directory) / "bookmarks.json"
            state = start(bookmark_file=path)
            try:
                assert "0 total" in run(state, "/recipes", "bookmarks")
                run(state, "/recipeweb", "beef stew", session=31)
                run(state, "/recipeweb", "--source mealdb beef stew", session=32)
                assert "Cook rice" in run(state, "/recipes", "show 1", session=31)
                assert "1 lb beef" in run(state, "/recipes", "show 1", session=32)
                assert "no such result" in run(state, "/recipes", "show 2", False, session=32)
                assert "privileged" in run(state, "/recipes", "bookmark 1", False, session=32)
                assert not path.exists()
                response = run(state, "/recipes", "bookmark 1", session=32, privileged=1)
                saved_id = next(line[6:] for line in response.splitlines() if line.startswith("UUID: "))
                assert uuid.UUID(saved_id).version == 4
                assert "Already bookmarked" in run(state, "/recipes", "bookmark 2", session=31, privileged=1)
                assert "1 total" in run(state, "/recipes", "bookmarks")
                assert saved_id in run(state, "/recipes", "bookmarks")
                assert path.stat().st_mode & 0o777 == 0o600
                data = json.loads(path.read_text())
                assert data["bookmarks"] == [{"uuid": saved_id, "source": "mealdb", "id": "52772", "title": "Fixture Beef Stew"}]
                assert "fixture-key" not in path.read_text()
            finally:
                descriptor.shutdown(state)
            state = start(bookmark_file=path)
            try:
                assert "no such result" in run(state, "/recipes", "show 1", False, session=32)
                assert "1 lb beef" in run(state, "/recipes", "show " + saved_id, session=99)
                assert "privileged" in run(state, "/recipes", "unbookmark " + saved_id, False)
                assert "1 total" in run(state, "/recipes", "bookmarks")
            finally:
                descriptor.shutdown(state)
            state = start(online=False, bookmark_file=path)
            try:
                assert "Source disabled" in run(state, "/recipes", "show " + saved_id)
                assert "Removed" in run(state, "/recipes", "unbookmark " + saved_id, privileged=1)
                assert "bookmark not found" in run(state, "/recipes", "show " + saved_id, False)
                assert json.loads(path.read_text()) == {"bookmarks": []}
            finally:
                descriptor.shutdown(state)
            path.write_text("invalid json")
            state = start(bookmark_file=path)
            try:
                assert "storage disabled" in run(state, "/recipes", "bookmarks", False)
                assert "chicken-rice-skillet" in run(state, "/recipes", "chicken")
                assert path.read_text() == "invalid json"
            finally:
                descriptor.shutdown(state)
        assert not ERRORS, ERRORS
        print("Recipe numbered selection, session isolation, UUID persistence, deduplication and privilege: PASS")
        print("Recipe online sources, disabled mode, URL encoding, source selection, response limits, partial failures and 40 concurrent calls: PASS")
    finally:
        os.environ.clear()
        os.environ.update(original_env)
        curl.curl_global_cleanup()


def daemon_tests(daemon_path, module_path, port):
    with tempfile.TemporaryDirectory(prefix="aid-recipes-online-") as directory:
        root = Path(directory)
        plugins = root / "plugins"
        plugins.mkdir(mode=0o700)
        shutil.copyfile(module_path, plugins / "recipes.so")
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
        env.update(AID_RECIPES_ONLINE="true", AID_RECIPES_MEALDB_KEY="fixture-key",
                   AID_RECIPES_TEST_PORT=str(port))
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
                    for prompt, expected in [("/help", "/recipeweb"),
                                             ("/recipes sources", "Online search: enabled"),
                                             ("/recipes online --source mealdb beef stew",
                                              "https://www.themealdb.com/meal/52772"),
                                             ("/recipes show 1", "1 lb beef")]:
                        client.send(prompt.encode())
                        result = client.recv(65535).decode()
                        assert expected in result, (prompt, result)
                    assert not GEMINI_REQUESTS
                    client.send(b"Find beef stew recipes online.")
                    result = client.recv(65535).decode()
                    assert "Fixture online recipe search succeeded." in result, (result, ERRORS)
                    assert len(GEMINI_REQUESTS) == 3 and not ERRORS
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
    print("Recipes online real UDP commands and Gemini automatic tool dispatch: PASS")


if __name__ == "__main__":
    server = FixtureServer(("127.0.0.1", 0), MockAPI)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        direct_tests(sys.argv[1], server.server_port)
        if len(sys.argv) > 2:
            daemon_tests(sys.argv[2], sys.argv[1], server.server_port)
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
