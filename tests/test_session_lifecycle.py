#!/usr/bin/env python3
"""Offline session retirement and bounded-memory regression."""
import base64
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer

DAEMON = str(Path(sys.argv[1]).resolve())
KEYGEN = str(Path(DAEMON).with_name("aid-keygen"))
UDP_ONLY = "--udp-only" in sys.argv[2:]
ENV = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
PROMPTS = []
SLOW_STARTED = threading.Event()
SLOW_RELEASE = threading.Event()


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = body["messages"][-1]["content"]
        current = prompt.rsplit("User request:\n", 1)[-1]
        # Store bounded evidence, not full histories, during the soak test.
        if not current.startswith("soak-"):
            PROMPTS.append(prompt)
        if current == "slow-request":
            SLOW_STARTED.set()
            assert SLOW_RELEASE.wait(8)
        content = "reply:" + current[:40]
        if current.startswith("soak-"):
            content += "z" * 4000
        response = json.dumps({"choices": [{"message": {"content": content}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


def udp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def udp_client(port):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.connect(("127.0.0.1", port))
    sock.settimeout(5)
    return sock


def request(sock, command):
    sock.send(command.encode())
    return sock.recv(65535).decode()


def stream_client(path):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(5)
    sock.connect(str(path))
    return sock


def stream_request(sock, command, suffix=b"AID>\n"):
    sock.sendall(command.encode() + b"\n")
    data = b""
    while not data.endswith(suffix):
        chunk = sock.recv(16384)
        assert chunk, data
        data += chunk
        assert len(data) < 65536, data
    return data.decode()


def wait_until(predicate, seconds=5):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if predicate():
            return
        time.sleep(0.05)
    raise AssertionError("condition did not become true")


def proc_value(pid, name):
    status = Path("/proc/{}/status".format(pid))
    if not status.exists():
        return None
    return int(re.search(r"^" + name + r":\s+(\d+)", status.read_text(), re.M).group(1))


def session_id(text):
    return int(re.search(r"Session: (\d+)", text).group(1))


def main():
    provider = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
    threading.Thread(target=provider.serve_forever, daemon=True).start()
    port = udp_port()
    with tempfile.TemporaryDirectory(prefix="aid-lifecycle-") as temp:
        path = Path(temp) / "aid.sock"
        config = Path(temp) / "aid.conf"
        password = subprocess.check_output([KEYGEN, "--enable-password", "test-only"]).decode().strip()
        config.write_text("""foreground=true
plugins_enabled=false
api_key=test-only
provider=openai
model=fixture
provider_base_url=http://127.0.0.1:{}
provider_endpoint=chat/completions
ai_retry_enabled=false
auto_chunk_enabled=false
max_sessions=4
max_ai_workers=2
session_idle_timeout=2
session_history_max=16384
session_history_turns=4
enable_password_hash={}
pid_file={}/aid.pid
log_file={}/aid.log
[listener:udp]
type=udp
bind=127.0.0.1
port={}
encryption=false
[listener:unix]
type=unix
path={}
encryption=false
terminator=\\n
response_terminator=\\n
""".format(provider.server_address[1], password, temp, temp, port, path))
        if UDP_ONLY:
            config.write_text(config.read_text().split("[listener:unix]")[0])
        # Validate startup precedence and all invalid values.
        command = [DAEMON, "-c", str(config), "--dump-config"]
        for args, env, expected in (([], ENV, 2), (["--session-idle-timeout", "3"], ENV, 3),
                                     (["--session-idle-timeout", "3"], dict(ENV, AID_SESSION_IDLE_TIMEOUT="0"), 0)):
            result = subprocess.check_output(command + args, env=env).decode()
            assert "runtime.session_idle_timeout={}\n".format(expected) in result
        for invalid in ("-1", "604801", "1junk", "", "999999999999999999999"):
            for args, env in ((["--session-idle-timeout", invalid], ENV),
                              ([], dict(ENV, AID_SESSION_IDLE_TIMEOUT=invalid))):
                result = subprocess.run(command + args, env=env, stdout=subprocess.DEVNULL,
                                        stderr=subprocess.DEVNULL, timeout=5)
                assert result.returncode != 0, invalid
        invalid_config = Path(temp) / "invalid.conf"
        invalid_config.write_text(config.read_text().replace("session_idle_timeout=2",
                                                             "session_idle_timeout=-1"))
        assert subprocess.run([DAEMON, "-c", str(invalid_config), "--dump-config"], env=ENV,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode != 0

        with open(str(Path(temp) / "daemon.log"), "w+") as log:
            daemon = subprocess.Popen([DAEMON, "-c", str(config)], env=ENV, stdout=log, stderr=log)
            try:
                if not UDP_ONLY:
                    wait_until(path.exists)
                with udp_client(port) as admin, udp_client(port) as peer, udp_client(port) as other:
                    admin.settimeout(0.2)
                    def ready():
                        try:
                            return "AID " in request(admin, "/version")
                        except (socket.timeout, ConnectionRefusedError):
                            return False
                    wait_until(ready)
                    admin.settimeout(5)
                    assert "Insufficient privilege" in request(admin, "/sessions timeout 0")
                    assert "Privileged mode enabled" in request(admin, "/enable test-only")
                    assert "Usage" in request(admin, "/sessions timeout 604801")
                    assert "0 seconds" in request(admin, "/sessions timeout 0")
                    old_id = session_id(request(peer, "/session"))
                    assert "reply:old-secret" in request(peer, "old-secret")
                    assert "Privileged mode enabled" in request(peer, "/enable test-only")
                    request(other, "/version")
                    time.sleep(2.6)
                    assert session_id(request(peer, "/session")) == old_id
                    assert "ENABLE" in request(peer, "/session")

                    request(other, "/version")
                    assert "2 seconds" in request(admin, "/sessions timeout 2")
                    assert "UDP idle timeout: 2 seconds" in request(admin, "/status")
                    assert "AI Retry:" in request(admin, "/ai retry status")
                    # A long provider request and queued request must survive the idle interval.
                    other.send(b"slow-request")
                    assert SLOW_STARTED.wait(5)
                    other.send(b"queued-request")
                    # No traffic from peer: its worker must disappear while other is busy.
                    for _ in range(12):
                        time.sleep(0.25)
                        request(admin, "/stats")
                    stats = request(admin, "/stats")
                    assert "Active sessions: 2\n" in stats and "Expired UDP sessions: 1\n" in stats, stats
                    SLOW_RELEASE.set()
                    assert "reply:slow-request" in other.recv(65535).decode()
                    assert "reply:queued-request" in other.recv(65535).decode()
                    # Same endpoint creates new ID, loses privilege, and has no prior server history.
                    assert request(peer, "/debug on").rstrip().endswith("AID>")
                    state = request(peer, "/session")
                    assert session_id(state) != old_id and "Privilege: USER" in state, state
                    request(peer, "fresh-after-expiry")
                    assert "old-secret" not in PROMPTS[-1]
                    context = base64.b64encode(b"USER:\nremember-client-cobalt\nASSISTANT:\nyes\n").decode()
                    assert "AID-MEMORY/1 OK" in request(peer, "/memory-chat-v1 " + context + " after-expiry")
                    assert "remember-client-cobalt" in PROMPTS[-1]
                    # Keep only admin alive; no workers or slots retained by disconnected UDP peers.
                    wait_until(lambda: "Active sessions: 1\n" in request(admin, "/stats"))
                    assert "Expired UDP sessions: 3\n" in request(admin, "/stats")
                    if proc_value(daemon.pid, "Threads") is not None:
                        wait_until(lambda: proc_value(daemon.pid, "Threads") == 2)
                    print("UDP idle expiry, disabled mode, busy/queue protection, fresh privilege and client recall: PASS")

                    if UDP_ONLY:
                        print("UNIX lifecycle tests: SKIPPED (explicit --udp-only)")
                    else:
                        # UNIX EOF while idle (after reply), and half-close with outstanding reply.
                        for index in range(24):
                            with stream_client(path) as stream:
                                if index % 2:
                                    stream.sendall(b"unix-half-close\n")
                                    stream.shutdown(socket.SHUT_WR)
                                    data = b""
                                    while True:
                                        chunk = stream.recv(4096)
                                        if not chunk:
                                            break
                                        data += chunk
                                    assert b"reply:unix-half-close" in data
                                else:
                                    assert "Privilege: USER" in stream_request(stream, "/session")
                            wait_until(lambda: "Active sessions: 1\n" in request(admin, "/stats"))
                        if proc_value(daemon.pid, "Threads") is not None:
                            wait_until(lambda: proc_value(daemon.pid, "Threads") == 2)
                        print("UNIX idle EOF, final response on half-close, slot reuse and worker reaping: PASS")

                    # Rolling 16 KiB budget; repeated large replies exercise saturated history.
                    assert "0 seconds" in request(admin, "/sessions timeout 0")
                    with udp_client(port) as soak:
                        for index in range(320):
                            prompt = "soak-{:04d} ".format(index) + "x" * 3500
                            assert request(soak, prompt).startswith("reply:soak-")
                            if index == 39:
                                warmup = proc_value(daemon.pid, "VmRSS")
                                threads = proc_value(daemon.pid, "Threads")
                        status = request(soak, "/session memory")
                        assert "Turns: 2/4" in status, status
                        rss = proc_value(daemon.pid, "VmRSS")
                        if rss is not None and warmup is not None:
                            assert rss <= warmup + 32768, (warmup, rss)
                            # Resolver threads may transiently exist; the final idle count must settle.
                            wait_until(lambda: proc_value(daemon.pid, "Threads") <= threads)
                        print("320-turn saturated-history soak: PASS (RSS warmup={} KiB, final={} KiB)".format(warmup, rss))
            except Exception:
                log.flush()
                log.seek(0)
                print(log.read()[-5000:], file=sys.stderr)
                raise
            finally:
                SLOW_RELEASE.set()
                daemon.terminate()
                try:
                    daemon.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    daemon.kill()
                    daemon.wait()
                    raise
                assert daemon.returncode == 0, daemon.returncode
                provider.shutdown()


if __name__ == "__main__":
    main()
