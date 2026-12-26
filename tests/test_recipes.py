#!/usr/bin/env python3
"""Native recipe library ABI, input bounds, concurrency and real UDP/tool dispatch."""
import concurrent.futures
import ctypes as C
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
from http.server import BaseHTTPRequestHandler

from http_compat import ThreadingHTTPServer
from test_weather import Descriptor, PluginIO


def direct_tests(module_path):
    module = C.CDLL(str(Path(module_path).resolve()))
    module.aid_plugin_get_descriptor.restype = C.POINTER(Descriptor)
    descriptor = module.aid_plugin_get_descriptor().contents
    assert descriptor.abi_version == 1 and descriptor.name == b"recipes"
    assert descriptor.operation_count == 4 and descriptor.initialize and descriptor.shutdown
    operations = {operation.command.decode(): operation for operation in
                  descriptor.operations[:descriptor.operation_count]}
    assert set(operations) == {"/recipe", "/recipes", "/recipeweb", "/recipeshow"}
    assert all(operation.flags == 13 for operation in operations.values())

    def start(path=None, success=True):
        if path is None:
            os.environ.pop("AID_RECIPES_FILE", None)
        else:
            os.environ["AID_RECIPES_FILE"] = str(path)
        state = C.c_void_p()
        status = descriptor.initialize(C.byref(state))
        assert (status == 0) == success, (path, status)
        assert bool(state) == success
        return state

    def run(state, command, message, success=True, capacity=8193):
        if isinstance(message, dict):
            message = json.dumps(message)
        payload = message.encode()
        output = C.create_string_buffer(capacity)
        io = PluginIO(C.sizeof(PluginIO), 1, 0, command.encode(), payload,
                      len(payload), output, capacity, 0)
        result = operations[command].execute(state, C.byref(io))
        response = output.value.decode()
        assert io.output_length == len(output.value) < capacity
        assert (result == 0) == success, (command, message[:80], result, response)
        return response

    original_env = os.environ.get("AID_RECIPES_FILE")
    try:
        state = start()
        try:
            result = run(state, "/recipes", "")
            assert result.count("\n- ") == 8
            assert "lemon-garlic-pasta" in result and "apple-cinnamon-oats" in result
            assert "Usage:" in run(state, "/recipes", "--help")
            assert "Usage:" in run(state, "/recipe", "")
            result = run(state, "/recipes", "CHICKEN rice")
            assert "chicken-rice-skillet:" in result and "lemon-garlic-pasta:" not in result
            assert "black-bean-chili:" in run(state, "/recipes", {"query": "beans paprika"})
            assert "No matching" in run(state, "/recipes", "unobtainium")
            assert run(state, "/recipes", {}) == run(state, "/recipes", "")
            original = run(state, "/recipe", "lemon-garlic-pasta")
            assert "Servings: 4 (original: 4)" in original
            assert "- 12 oz dry pasta" in original and "1. Cook pasta" in original
            scaled = run(state, "/recipe", "lemon-garlic-pasta --servings 8")
            assert "Servings: 8 (original: 4)" in scaled and "- 24 oz dry pasta" in scaled
            assert "- 8 garlic cloves" in scaled and "- salt and black pepper (as needed)" in scaled
            assert "Directions are unchanged" in scaled
            assert scaled == run(state, "/recipes", "scale lemon-garlic-pasta 8")
            assert "Recipes:" in run(state, "/recipes", "scale lemon-garlic-pasta 0", False)
            assert "Recipes:" in run(state, "/recipes", "scale lemon-garlic-pasta 8 --bad", False)
            metric = run(state, "/recipe", {"id": "lemon-garlic-pasta", "servings": 8, "metric": True})
            assert "- 680.4 g dry pasta" in metric and "- 88.72 mL olive oil" in metric
            assert "- 8 garlic cloves" in metric and "approximate US volume/mass" in metric
            for message in ["missing", "a/b", "../secret", "lemon-garlic-pasta --servings 0",
                            "lemon-garlic-pasta --servings 101", "lemon-garlic-pasta --servings -1",
                            "lemon-garlic-pasta --servings 2.5", "lemon-garlic-pasta --metric --metric",
                            "lemon-garlic-pasta --servings 2 --servings 3", "lemon-garlic-pasta --extra",
                            '{"id":"lemon-garlic-pasta","metric":"true"}',
                            '{"id":"lemon-garlic-pasta","servings":1.5}',
                            '{"id":"lemon-garlic-pasta","servings":false}',
                            '{"id":"lemon-garlic-pasta","path":"/etc/passwd"}',
                            '{"id":"lemon-garlic-pasta"}trailing', '{"id":"a\\u0000b"}',
                            "{}"]:
                assert "Recipes:" in run(state, "/recipe", message, False)
            for message in ["x"*161, "x"*16385, "x\x00y", "x\x1by",
                            '{"query":2}', '{"query":"chicken","extra":1}',
                            '{"query":"a\\u0000b"}', '{"query":"beans"}junk']:
                assert "Recipes:" in run(state, "/recipes", message, False)
            assert run(state, "/recipe", "lemon-garlic-pasta", False, capacity=5) == ""

            def parallel(servings):
                result = run(state, "/recipe", {"id": "lemon-garlic-pasta", "servings": servings})
                assert "Servings: {} (original: 4)".format(servings) in result
                assert "- {} oz dry pasta".format(servings * 3) in result
                assert "black-bean-chili:" in run(state, "/recipes", "chili")
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                list(pool.map(parallel, list(range(1, 101))*4))
        finally:
            descriptor.shutdown(state)
        print("Recipes built-ins, search, scaling, metric, bounds and 800 concurrent calls: PASS")

        example = Path(__file__).resolve().parent.parent / "plugins/recipes/recipes.example.json"
        data = json.loads(example.read_text())
        with tempfile.TemporaryDirectory(prefix="aid-recipe-library-") as directory:
            root = Path(directory)
            path = root / "recipes.json"

            def write(document):
                path.write_text(json.dumps(document))
                path.chmod(0o600)

            write(data)
            state = start(path)
            try:
                # The library is a startup snapshot, not repeatedly read from disk.
                path.unlink()
                assert "herb-roasted-potatoes:" in run(state, "/recipes", "potato")
                assert "lemon-garlic-pasta:" not in run(state, "/recipes", "")
                result = run(state, "/recipe", "herb-roasted-potatoes --servings 8 --metric")
                assert "- 1814 g small potatoes" in result and "Servings: 8" in result
            finally:
                descriptor.shutdown(state)

            # Search output bound and unique ID enforcement.
            many = {"recipes": [dict(data["recipes"][0], id="test-{}".format(index))
                                for index in range(20)]}
            write(many)
            state = start(path)
            try:
                result = run(state, "/recipes", "potato")
                assert "Showing 12 of 20" in result and result.count("\n- ") == 12
            finally:
                descriptor.shutdown(state)
            for bad in [{"recipes": []}, {"recipes": [data["recipes"][0]] * 2},
                        {"recipes": [dict(data["recipes"][0], servings=0)]},
                        {"recipes": [dict(data["recipes"][0], id="../path")]},
                        {"recipes": [dict(data["recipes"][0], extra="x")]},
                        {"recipes": [dict(data["recipes"][0], steps=["a"*241])]},
                        {"recipes": [dict(data["recipes"][0], title="Bad\x1b[31m")]},
                        {"recipes": [dict(data["recipes"][0], ingredients=[
                            {"name": "salt", "quantity": -1, "unit": "tsp"}])]},
                        {"recipes": [dict(data["recipes"][0], ingredients=[
                            {"name": "salt", "quantity": None, "unit": "tsp"}])]},
                        {"recipes": [dict(data["recipes"][0], ingredients=[
                            {"name": "salt", "quantity": float("inf"), "unit": "tsp"}])]},
                        {"recipes": [dict(data["recipes"][0], ingredients=[
                            {"name": "salt", "quantity": 1, "unit": "tsp", "extra": "x"}])]}]:
                write(bad)
                start(path, False)
            path.write_text(json.dumps(data) + "trailing")
            start(path, False)
            path.write_bytes(b"X" * (256 * 1024 + 1))
            start(path, False)
            write(data)
            path.chmod(0o666)
            start(path, False)
            path.chmod(0o600)
            link = root / "link.json"
            link.symlink_to(path)
            start(link, False)
            fifo = root / "fifo"
            os.mkfifo(str(fifo))
            start(fifo, False)
            start(root / "missing.json", False)
            start(root, False)
        print("Recipes custom JSON, immutable startup snapshot, output caps and untrusted file/schema rejection: PASS")
    finally:
        if original_env is None:
            os.environ.pop("AID_RECIPES_FILE", None)
        else:
            os.environ["AID_RECIPES_FILE"] = original_env


class MockGemini(BaseHTTPRequestHandler):
    errors = []
    requests = 0

    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert self.path.startswith("/v1beta/models/test:generateContent?key=")
            declarations = [item for group in body["tools"] for item in group["functionDeclarations"]]
            assert {item["name"] for item in declarations} == {"recipes", "recipe", "recipeweb", "recipeshow"}, declarations
            if len(body["contents"]) == 1:
                parts = [{"functionCall": {"name": "recipes", "id": "search-1",
                                         "args": {"query": "chicken rice"}},
                         "thoughtSignature": "search-signature"}]
            elif len(body["contents"]) == 3:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["id"] == "search-1" and answer["name"] == "recipes"
                assert "chicken-rice-skillet:" in answer["response"]["output"], answer
                assert body["contents"][1]["parts"][0]["thoughtSignature"] == "search-signature"
                parts = [{"functionCall": {"name": "recipe", "id": "detail-1",
                                         "args": {"id": "chicken-rice-skillet", "servings": 8,
                                                  "metric": True}},
                         "thoughtSignature": "detail-signature"}]
            else:
                answer = body["contents"][-1]["parts"][0]["functionResponse"]
                assert answer["id"] == "detail-1" and answer["name"] == "recipe"
                output = answer["response"]["output"]
                assert "Servings: 8 (original: 4)" in output and "946.4 mL fully cooked chicken" in output
                assert body["contents"][3]["parts"][0]["thoughtSignature"] == "detail-signature"
                parts = [{"text": "Fixture recipe for eight servings succeeded."}]
            response = {"candidates": [{"content": {"role": "model", "parts": parts},
                                        "finishReason": "STOP"}]}
            self.__class__.requests += 1
            status = 200
        except Exception as error:
            self.__class__.errors.append(repr(error))
            response = {"error": "fixture validation failed"}
            status = 500
        payload = json.dumps(response).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


def daemon_tests(daemon_path, module_path):
    server = ThreadingHTTPServer(("127.0.0.1", 0), MockGemini)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="aid-recipes-test-") as directory:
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
                                ("/help", "/recipes"),
                                ("/plugins info recipes", "Operations: 4"),
                                ("/recipes chicken rice", "chicken-rice-skillet:"),
                                ("/recipeweb chili", "online search disabled"),
                                ("/recipes sources", "Online search: disabled"),
                                ("/recipe chicken-rice-skillet --servings 8", "- 4 cup fully cooked chicken"),
                                ("/recipe missing", "recipe not found")]:
                            client.send(prompt.encode())
                            response = client.recv(65535).decode()
                            assert expected in response, (prompt, response)
                        assert MockGemini.requests == 0
                        client.send(b"Find a chicken and rice recipe for eight people, in metric units.")
                        result = client.recv(65535).decode()
                        assert "Fixture recipe for eight servings succeeded." in result, (result, MockGemini.errors)
                        assert MockGemini.requests == 3 and not MockGemini.errors, MockGemini.errors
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
        print("Recipes real UDP /help, provider-free manual commands and sequential Gemini search/detail: PASS")
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


if __name__ == "__main__":
    direct_tests(sys.argv[1])
    if len(sys.argv) > 2:
        daemon_tests(sys.argv[2], sys.argv[1])
