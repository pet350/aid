#!/usr/bin/env python3
"""Local end-to-end plugin tests; no external provider calls."""
import os
import json
import threading
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time

daemon_path = pathlib.Path(sys.argv[1]).resolve()
fixture_path = pathlib.Path(sys.argv[2]).resolve()
example_path = pathlib.Path(sys.argv[3]).resolve()
encrypted_helper = pathlib.Path(sys.argv[4]).resolve()

provider_prompts = []

class MockProvider(BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        provider_prompts.append(body["messages"][-1]["content"])
        response = json.dumps({"choices": [{"message": {"content": "mock provider reply"}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def log_message(self, *_args):
        pass

def port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]

def request(sock, message, expected):
    sock.send(message.encode())
    response = sock.recv(65535).decode()
    assert expected in response, (message, response)
    return response

with ThreadingHTTPServer(("127.0.0.1", 0), MockProvider) as provider, \
     tempfile.TemporaryDirectory(prefix="aid-plugin-test-") as temporary:
    provider_thread = threading.Thread(target=provider.serve_forever, daemon=True)
    provider_thread.start()
    root = pathlib.Path(temporary)
    plugins = root / "plugins"
    plugins.mkdir(mode=0o700)
    shutil.copyfile(example_path, plugins / "example.so")
    shutil.copyfile(fixture_path / "fixture.so", plugins / "fixture.so")
    shutil.copyfile(fixture_path / "bad-abi.so", plugins / "bad-abi.so")
    shutil.copyfile(fixture_path / "collision.so", plugins / "collision.so")
    shutil.copyfile(example_path, plugins / "untrusted.so")
    (plugins / "untrusted.so").chmod(0o666)
    (plugins / "symlink.so").symlink_to(example_path)
    unix_path = root / "aid.sock"
    skip_unix = os.environ.get("AID_TEST_SKIP_UNIX") == "1"
    udp_port, encrypted_port = port(), port()
    while udp_port == encrypted_port:
        encrypted_port = port()
    password_hash = subprocess.check_output(
        [str(daemon_path.with_name("aid-keygen")), "--enable-password", "test-password"],
        universal_newlines=True).strip()
    config = root / "aid.conf"
    configuration = f"""foreground=true
provider=GPT
model=test
provider_base_url=http://127.0.0.1:{provider.server_port}/v1
api_key=not-a-real-key
enable_password_hash={password_hash}
master_key=test-key
ai_retry_enabled=false
plugins_enabled=true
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
"""
    if not skip_unix:
        configuration += f"""[listener:unix]
type=unix
path={unix_path}
encryption=false
"""
    config.write_text(configuration)
    env = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
    with open(root / "daemon.log", "w+") as log:
        daemon = subprocess.Popen([str(daemon_path), "-c", str(config)],
                                  stdout=log, stderr=log, env=env)
        try:
            deadline = time.monotonic() + 5
            while True:
                log.flush()
                if "session manager ready" in (root / "daemon.log").read_text():
                    break
                assert daemon.poll() is None, "daemon failed to start"
                assert time.monotonic() < deadline, "startup timeout"
                time.sleep(0.05)
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as user, \
                 socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as admin:
                for client in (user, admin):
                    client.settimeout(8)
                    client.connect(("127.0.0.1", udp_port))
                status = request(user, "/plugins", "Loaded: 2/32")
                assert "example" in status and "fixture" in status
                help_text = request(user, "/help", "/echo")
                assert "/plugin-test" not in help_text
                request(user, "/echo hello from AID", "hello from AID")
                request(user, "/plugin-test", "Insufficient privilege")
                request(user, "/plugins disable example", "Insufficient privilege")
                request(admin, "/enable test-password", "Privileged mode enabled")
                request(admin, "/help", "/plugin-test")
                request(admin, "/plugin-test", "Plugin ABI 1 OK")
                request(admin, "/plugins disable example", "disabled")
                request(user, "/echo hello", "Plugin is disabled")
                assert "/echo" not in request(user, "/help", "PLUGIN COMMANDS")
                request(admin, "/plugins enable example", "enabled")
                request(user, "/echo again", "again")
                request(user, "/bad-output-test", "invalid output")
                request(user, "/echo " + "x" * 8193, "operation failed")
                request(user, "/echo " + "x" * 16385, "exceeds maximum")
                # Callback must not hold listener or registry lock. Confirm it
                # is active before disabling; the already-running call finishes.
                user.send(b"/slow-test")
                deadline = time.monotonic() + 1
                while True:
                    status = request(admin, "/plugins status", "fixture")
                    if any("fixture" in line and "active=1" in line for line in status.splitlines()):
                        break
                    assert time.monotonic() < deadline, status
                request(admin, "/plugins disable fixture", "disabled")
                assert b"slow plugin finished" in user.recv(65535)
                request(user, "/slow-test", "Plugin is disabled")
                request(admin, "/plugins enable fixture", "enabled")
                request(user, "/not-a-plugin", "Unknown command")
                assert not provider_prompts, provider_prompts
                request(user, "ordinary AI question", "mock provider reply")
                assert len(provider_prompts) == 1 and "ordinary AI question" in provider_prompts[0]
                assert "hello from AID" not in provider_prompts[0]
                print("PLUGIN_PROVIDER_SEPARATION=PASS")
                if not skip_unix:
                    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as stream:
                        stream.settimeout(8)
                        stream.connect(str(unix_path))
                        stream.sendall(b"/echo unix transport\n")
                        response = b""
                        while b"unix transport" not in response:
                            part = stream.recv(4096)
                            assert part
                            response += part
                else:
                    print("PLUGIN_UNIX=SKIPPED (explicit test setting)")
                subprocess.run([str(encrypted_helper), str(encrypted_port),
                                "test-key", "/echo encrypted plugin", "encrypted plugin"],
                               check=True, timeout=8)
        finally:
            daemon.terminate()
            try:
                daemon.wait(timeout=8)
            except subprocess.TimeoutExpired:
                daemon.kill()
                daemon.wait()
            provider.shutdown()
            provider_thread.join(timeout=2)
            log.seek(0)
            logs = log.read()
            if sys.exc_info()[0] or daemon.returncode:
                print(logs)
    assert daemon.returncode == 0
    assert "bad-abi.so" in logs and "collision.so" in logs
    assert "untrusted.so" in logs and "symlink.so" in logs
    print("PLUGIN_LOADING_VALIDATION_COMMANDS_PRIVILEGE_CONCURRENCY_TRANSPORTS=PASS")
