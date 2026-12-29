#!/usr/bin/env python3
"""Exercise real daemon and text client against a local provider, no API key needed."""
import base64
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer

DAEMON = str(Path(sys.argv[1]).resolve())
CLIENT = str(Path(sys.argv[2]).resolve())
KEYGEN = str(Path(DAEMON).with_name("aid-keygen"))
ENV = {k: v for k, v in os.environ.items() if not k.startswith("AID_")}
PROMPTS = []
KEY = "local-test-key"

class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = body["messages"][-1]["content"]
        PROMPTS.append(prompt)
        current = prompt.rsplit("User request:\n", 1)[-1]
        response = json.dumps({"choices": [{"message": {"content": "reply:" + current[:40]}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

def port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]

def connection(port_number):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.connect(("127.0.0.1", port_number))
    sock.settimeout(5)
    return sock

def request(sock, text):
    sock.send(text.encode())
    return sock.recv(65535).decode()

def frame(context, current):
    return "/memory-chat-v1 " + (base64.b64encode(context.encode()).decode() if context else "-") + " " + current

def main():
    provider = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
    threading.Thread(target=provider.serve_forever, daemon=True).start()
    plain, encrypted = port(), port()
    while encrypted == plain:
        encrypted = port()
    with tempfile.TemporaryDirectory(prefix="aid-memory-") as temp:
        config = Path(temp) / "aid.conf"
        password = subprocess.check_output([KEYGEN, "--enable-password", "test-only"]).decode().strip()
        config.write_text("""foreground=true
plugins_enabled=false
api_key=test-only
provider=openai
model=test
provider_base_url=http://127.0.0.1:{}
provider_endpoint=chat/completions
ai_retry_enabled=false
auto_chunk_enabled=true
auto_chunk_max=128
auto_chunk_overlap=0
session_history_enabled=true
session_history_max=1024
session_history_turns=3
master_key={}
enable_password_hash={}
pid_file={}/aid.pid
log_file={}/aid.log
[listener:plain]
type=udp
bind=127.0.0.1
port={}
encryption=false
[listener:encrypted]
type=udp
bind=127.0.0.1
port={}
encryption=true
""".format(provider.server_address[1], KEY, password, temp, temp, plain, encrypted))
        # All startup sources accept validated settings, with env taking precedence.
        dump = subprocess.run([DAEMON, "-c", str(config), "--session-history-turns", "5", "--dump-config"],
                              env=dict(ENV, AID_SESSION_HISTORY_TURNS="9"), stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, universal_newlines=True, timeout=10)
        assert dump.returncode == 0 and "memory.max_turns=9" in dump.stdout, dump
        for bad in ("0", "-1", "4097", "32junk"):
            result = subprocess.run([DAEMON, "-c", str(config), "--session-history-turns", bad, "--dump-config"],
                                    env=ENV, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert result.returncode != 0, bad
        process = subprocess.Popen([DAEMON, "-c", str(config)], env=ENV, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            with connection(plain) as sock, connection(plain) as another:
                sock.settimeout(0.2)
                for _ in range(80):
                    try:
                        if "AID " in request(sock, "/version"):
                            break
                    except (socket.timeout, ConnectionRefusedError):
                        assert process.poll() is None
                        time.sleep(0.05)
                else:
                    raise AssertionError("daemon failed to start")
                sock.settimeout(5)
                for index in range(20):
                    assert "reply:turn-{:04d}".format(index) in request(sock, "turn-{:04d}".format(index))
                assert len(PROMPTS) == 20, "history must not trigger auto-chunking"
                assert "turn-0016" in PROMPTS[-1] and "turn-0015" not in PROMPTS[-1]
                assert "Turns: 3/3" in request(sock, "/session memory")
                assert "turn-0019" not in request(another, "other")
                assert "turn-0019" not in PROMPTS[-1]
                assert "cleared" in request(sock, "/session memory clear")
                request(sock, "after-clear")
                assert "turn-0019" not in PROMPTS[-1]
                assert "Insufficient privilege" in request(sock, "/session memory set turns 2")
                assert "Privileged mode enabled" in request(sock, "/enable test-only")
                assert "Turns: 1/2" in request(sock, "/session memory set turns 2")
                assert "Usage" in request(sock, "/session memory set bytes -1")
                assert "disabled" in request(sock, "/session memory set enabled false")
                assert "Turns: 0/2" in request(sock, "/session memory")
                assert "Invalid memory request" in request(sock, frame("secret", "test"))
                assert "enabled" in request(sock, "/session memory set enabled true")
                request(sock, "/disable")
                # New source port: client-owned history establishes context without privilege.
                assert "AID-MEMORY/1 OK" in request(another, frame("USER:\nNAT-fact\nASSISTANT:\nyes\n", "after-NAT"))
                assert "NAT-fact" in PROMPTS[-1] and "other" not in PROMPTS[-1]
                request(another, "ordinary")
                assert "NAT-fact" not in PROMPTS[-1] and "after-NAT" in PROMPTS[-1]
                assert "Invalid memory request" in request(another, frame("", "/enable test-only"))
                assert "USER" in request(another, "/session")

            # Real client, AID1 UDP, negotiated client-owned history and local clear.
            before = len(PROMPTS)
            process_client = subprocess.run([CLIENT, "--host", "127.0.0.1", "--port", str(encrypted),
                "--encrypt", "--key", KEY, "--memory", "--no-color", "--timeout", "5"],
                input="my-old-fact\nsecond-message\nthird-message\nfourth-message\n/memory status\n/memory clear\nnew-topic\n/quit\n",
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True, env=ENV, timeout=30)
            assert process_client.returncode == 0, process_client
            assert "Turns: 4/500" in process_client.stdout, process_client.stdout
            assert len(PROMPTS) == before + 5
            assert "my-old-fact" in PROMPTS[-2] and "my-old-fact" not in PROMPTS[-1]
            assert PROMPTS[-2].count("USER:\nmy-old-fact\n") == 1
            # Explicit file resumes in a new client process / new UDP session.
            saved = Path(temp) / "chat.memory"
            options = [CLIENT, "--host", "127.0.0.1", "--port", str(encrypted),
                       "--encrypt", "--key", KEY, "--memory-file", str(saved), "--no-color", "--timeout", "5"]
            def run_client(lines):
                return subprocess.run(options, input=lines, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      universal_newlines=True, env=ENV, timeout=30)
            assert run_client("persistent-car-fact\n/quit\n").returncode == 0
            assert (saved.stat().st_mode & 0o777) == 0o600
            assert run_client("remember the fact?\n/quit\n").returncode == 0
            assert "persistent-car-fact" in PROMPTS[-1]
            original = saved.read_bytes()
            saved.chmod(0o644)
            assert run_client("/quit\n").returncode != 0
            assert saved.read_bytes() == original
            saved.chmod(0o600)
            assert run_client("/memory clear\n/quit\n").returncode == 0
            assert saved.read_bytes() == b"AID-MEMORY-FILE 1\n"
            saved.write_bytes(b"broken memory file")
            assert run_client("/quit\n").returncode != 0
            assert saved.read_bytes() == b"broken memory file"
            print("Memory persistence: separate client processes, mode 0600, clear, refuse unsafe permissions and corrupt files: PASS")
            print("Memory daemon: rolling history, isolation, runtime limits, clear, no history auto-chunking, client-context validation and NAT rebind: PASS")
            print("Memory text client: real AID1 negotiation, history beyond daemon limit, no duplicate history, clear: PASS")
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            provider.shutdown()
            provider.server_close()

if __name__ == "__main__":
    main()
