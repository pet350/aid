#!/usr/bin/env python3
"""Local integration test for AID runtime listener management and multi-listener support."""
import json
import os
import pty
from pathlib import Path
import re
import select
import signal
import socket
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer

AID = os.path.abspath(os.sys.argv[1] if len(os.sys.argv) > 1 else "./aid")
ENCRYPTED_CLIENT = os.path.abspath(os.sys.argv[2]) if len(os.sys.argv) > 2 else None
MASTER_KEY = "aid-044-integration-test-key"
EXPECTED_VERSION = ("AID " + (Path(__file__).resolve().parents[1] / "VERSION").read_text().strip()).encode()
assert subprocess.check_output([AID, "--version"]).strip() == EXPECTED_VERSION

active_lock = threading.Lock()
active_requests = 0
max_active_requests = 0

class MockProvider(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def do_POST(self):
        global active_requests, max_active_requests
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        with active_lock:
            active_requests += 1
            max_active_requests = max(max_active_requests, active_requests)
        try:
            request_json = json.loads(body.decode("utf-8"))
            content = request_json["messages"][-1]["content"]
            match = re.search(r"test-token-\d+", content)
            token = match.group(0) if match else "provider-reply"
            time.sleep(0.25)
            response = json.dumps({"choices": [{"message": {"content": "reply:" + token}}]}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)
        finally:
            with active_lock:
                active_requests -= 1
    def log_message(self, *_args):
        pass


def free_udp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def recv_udp(sock, token=None, timeout=5):
    sock.settimeout(timeout)
    data, _ = sock.recvfrom(65535)
    if token and token not in data:
        raise AssertionError(f"expected {token!r} in UDP response, got {data!r}")
    return data


def recv_stream_until(sock, token=b"AID>", timeout=3):
    sock.settimeout(timeout)
    data = b""
    while token not in data and len(data) < 16384:
        part = sock.recv(4096)
        if not part:
            break
        data += part
    return data


def main():
    global max_active_requests
    provider = ThreadingHTTPServer(("127.0.0.1", 0), MockProvider)
    provider_thread = threading.Thread(target=provider.serve_forever, daemon=True)
    provider_thread.start()
    provider_url = f"http://127.0.0.1:{provider.server_address[1]}"

    ports = [free_udp_port() for _ in range(5)]
    while len(set(ports)) != len(ports):
        ports = [free_udp_port() for _ in range(5)]
    master_fd, slave_fd = pty.openpty()
    serial_path = os.ttyname(slave_fd)
    master_fd_2, slave_fd_2 = pty.openpty()
    serial_path_2 = os.ttyname(slave_fd_2)
    master_fd_3, slave_fd_3 = pty.openpty()
    serial_path_3 = os.ttyname(slave_fd_3)
    temporary_directory = tempfile.mkdtemp(prefix="aid-044-test-")
    unix_path = os.path.join(temporary_directory, "aid.sock")
    unix_path_2 = os.path.join(temporary_directory, "admin.sock")
    enable_hash = subprocess.check_output([os.path.join(os.path.dirname(AID), "aid-keygen"),
                                           "--enable-password", "test-password"], universal_newlines=True).strip()
    config_path = os.path.join(temporary_directory, "aid.conf")
    with open(config_path, "w", encoding="utf-8") as config_file:
        config_file.write(f"""foreground=true
verbose=false
debug=false
max_sessions=32
max_ai_workers=8
max_queued_requests=8
max_listeners=12
session_history_max=131072
provider=openai
model=mock-test-model
provider_base_url={provider_url}
provider_endpoint=chat/completions
api_key=test-api-key
master_key={MASTER_KEY}
enable_password_hash={enable_hash}
encryption_enabled=false
ai_retry_enabled=false

[listener:udp-a]
type=udp
enabled=true
bind=127.0.0.1
port={ports[0]}
encryption=false

[listener:udp-conflict]
type=udp
enabled=true
bind=127.0.0.1
port={ports[0]}
encryption=false

[listener:udp-b]
type=udp
enabled=true
bind=127.0.0.1
port={ports[1]}
encryption=false

[listener:udp-encrypted]
type=udp
enabled=true
bind=127.0.0.1
port={ports[2]}
encryption=true

[listener:local]
type=unix
enabled=true
path={unix_path}
encryption=false
terminator=\\n
response_terminator=\\n
[listener:local-secondary]
type=unix
enabled=true
path={unix_path_2}
encryption=false
terminator=\\n
response_terminator=\\n
[listener:serial-test]
type=serial
enabled=true
device={serial_path}
baud=115200
data_bits=8
stop_bits=1
parity=none
encryption=false
terminator=\\n
response_terminator=\\n
[listener:serial-secondary]
type=serial
enabled=true
device={serial_path_2}
baud=9600
data_bits=8
stop_bits=1
parity=none
encryption=false
terminator=\\n
response_terminator=\\n
""")

    # CLI listener overrides are superseded by per-listener environment variables.
    precedence_env = os.environ.copy()
    precedence_env["AID_LISTENER_UDP_A_PORT"] = str(ports[4])
    precedence = subprocess.run([AID, "--config", config_path,
                                 "--listener-override", f"udp-a.port={ports[3]}",
                                 "--dump-config"], env=precedence_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True, timeout=5)
    assert precedence.returncode == 0, precedence.stderr
    assert f"listener.udp-a.endpoint=127.0.0.1:{ports[4]}" in precedence.stdout, precedence.stdout
    print("CONFIG_CLI_ENV_PRECEDENCE=PASS")

    # Existing 0.4.3 single-listener settings remain supported.
    legacy_config = os.path.join(temporary_directory, "legacy.conf")
    with open(legacy_config, "w", encoding="utf-8") as legacy_file:
        legacy_file.write(f"io_type=udp\nudp_bind_address=127.0.0.1\nudp_port={ports[0]}\nmax_sessions=32\n")
    legacy_result = subprocess.run([AID, "--config", legacy_config, "--max-sessions", "4", "--dump-config"],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True, timeout=5)
    assert legacy_result.returncode == 0, legacy_result.stderr
    assert "listeners.count=1" in legacy_result.stdout, legacy_result.stdout
    assert f"listener.default.endpoint=127.0.0.1:{ports[0]}" in legacy_result.stdout, legacy_result.stdout
    assert "runtime.max_ai_workers=4" in legacy_result.stdout, legacy_result.stdout
    print("LEGACY_CONFIG_COMPATIBILITY=PASS")

    daemon = subprocess.Popen([AID, "--config", config_path], stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, universal_newlines=True)
    udp_a = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_b = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        deadline = time.time() + 5
        while time.time() < deadline:
            if os.path.exists(unix_path):
                break
            if daemon.poll() is not None:
                raise AssertionError("daemon exited during startup: " + daemon.stdout.read())
            time.sleep(0.05)
        assert os.path.exists(unix_path), "UNIX listener was not created"
        assert os.path.exists(unix_path_2), "second UNIX listener was not created"

        for sock, port in ((udp_a, ports[0]), (udp_b, ports[1])):
            sock.sendto(b"/status", ("127.0.0.1", port))
            response = recv_udp(sock, b"Provider:")
            assert b"Listeners: 8" in response, response
        print("MULTIPLE_UDP_LISTENERS=PASS")

        # Listener introspection and mode-aware help expose privileged commands.
        udp_a.sendto(b"/help", ("127.0.0.1", ports[0]))
        help_response = recv_udp(udp_a, b"/debug on")
        assert b"Current privilege: USER" in help_response
        assert b"/debug status" in help_response and b"/verbose status" in help_response
        assert b"/listeners add udp <name> <port>" in help_response and b"/listeners reset <name>" in help_response
        udp_b.sendto(b"/debug on", ("127.0.0.1", ports[1]))
        assert b"Insufficient privilege" in recv_udp(udp_b, b"Insufficient privilege")
        udp_b.sendto(b"/disable", ("127.0.0.1", ports[1]))
        assert b"Already in user mode" in recv_udp(udp_b, b"Already in user mode")
        print("CISCO_STYLE_HELP=PASS")

        udp_a.sendto(b"/enable test-password", ("127.0.0.1", ports[0]))
        assert b"Privileged mode enabled" in recv_udp(udp_a, b"AID#")
        udp_a.sendto(b"/help", ("127.0.0.1", ports[0]))
        assert b"Current privilege: PRIVILEGED" in recv_udp(udp_a, b"Current privilege: PRIVILEGED")
        udp_a.sendto(b"/session", ("127.0.0.1", ports[0]))
        assert b"Privilege: ENABLE" in recv_udp(udp_a, b"Privilege:")
        udp_b.sendto(b"/session", ("127.0.0.1", ports[1]))
        assert b"Privilege: USER" in recv_udp(udp_b, b"Privilege:")
        udp_a.sendto(b"/debug on", ("127.0.0.1", ports[0]))
        recv_udp(udp_a, b"Debug enabled")
        udp_b.sendto(b"/debug status", ("127.0.0.1", ports[1]))
        assert b"Debug: enabled" in recv_udp(udp_b, b"Debug:")
        udp_b.sendto(b"/verbose status", ("127.0.0.1", ports[1]))
        assert b"Verbose: disabled" in recv_udp(udp_b, b"Verbose:")
        udp_b.sendto(b"/ai retry status", ("127.0.0.1", ports[1]))
        assert b"AI Retry: disabled" in recv_udp(udp_b, b"AI Retry:")
        print("SESSION_PRIVILEGE_AND_BOOLEAN_STATUS=PASS")

        # Runtime listener lifecycle commands must add, stop, and restart only the named endpoint.
        runtime_port = ports[3]
        udp_a.sendto(f"/listeners add udp runtime-added {runtime_port} 127.0.0.1".encode(), ("127.0.0.1", ports[0]))
        add_response = recv_udp(udp_a, b"Listener 'runtime-added' added")
        assert b"started" in add_response, add_response
        runtime_client = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        runtime_client.settimeout(2)
        runtime_client.sendto(b"/version", ("127.0.0.1", runtime_port))
        assert EXPECTED_VERSION in recv_udp(runtime_client, EXPECTED_VERSION)
        udp_a.sendto(b"/listeners stop runtime-added", ("127.0.0.1", ports[0]))
        assert b"stopped" in recv_udp(udp_a, b"stopped")
        runtime_client.sendto(b"/version", ("127.0.0.1", runtime_port))
        try:
            runtime_client.recvfrom(65535)
            raise AssertionError("stopped runtime listener still responded")
        except socket.timeout:
            pass
        udp_a.sendto(b"/listeners reset runtime-added", ("127.0.0.1", ports[0]))
        assert b"reset and started" in recv_udp(udp_a, b"reset and started")
        runtime_client.sendto(b"/version", ("127.0.0.1", runtime_port))
        assert EXPECTED_VERSION in recv_udp(runtime_client, EXPECTED_VERSION)
        runtime_client.close()

        runtime_unix_path = os.path.join(temporary_directory, "runtime.sock")
        udp_a.sendto(f"/listeners add unix runtime-unix {runtime_unix_path}".encode(), ("127.0.0.1", ports[0]))
        assert b"Listener 'runtime-unix' added" in recv_udp(udp_a, b"Listener 'runtime-unix' added")
        assert os.path.exists(runtime_unix_path), "runtime UNIX socket was not created"
        udp_a.sendto(b"/listeners stop runtime-unix", ("127.0.0.1", ports[0]))
        assert b"stopped" in recv_udp(udp_a, b"stopped")
        assert not os.path.exists(runtime_unix_path), "stopped runtime UNIX socket path still exists"
        udp_a.sendto(b"/listeners reset runtime-unix", ("127.0.0.1", ports[0]))
        assert b"reset and started" in recv_udp(udp_a, b"reset and started")
        assert os.path.exists(runtime_unix_path), "reset runtime UNIX socket was not recreated"
        runtime_unix_client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        runtime_unix_client.settimeout(3)
        runtime_unix_client.connect(runtime_unix_path)
        runtime_unix_client.sendall(b"/version\n")
        assert EXPECTED_VERSION in recv_stream_until(runtime_unix_client, EXPECTED_VERSION)
        runtime_unix_client.close()
        runtime_serial_add = f"/listeners add serial runtime-serial {serial_path_3} 115200".encode()
        udp_a.sendto(runtime_serial_add, ("127.0.0.1", ports[0]))
        assert b"Listener 'runtime-serial' added" in recv_udp(udp_a, b"Listener 'runtime-serial' added")
        os.write(master_fd_3, b"/status\n")
        readable, _, _ = select.select([master_fd_3], [], [], 3)
        assert readable, "runtime serial listener returned no response"
        runtime_serial_response = os.read(master_fd_3, 8192)
        assert b"Provider:" in runtime_serial_response, runtime_serial_response
        udp_a.sendto(b"/listeners stop runtime-serial", ("127.0.0.1", ports[0]))
        assert b"stopped" in recv_udp(udp_a, b"stopped")
        udp_a.sendto(b"/listeners reset runtime-serial", ("127.0.0.1", ports[0]))
        assert b"reset and started" in recv_udp(udp_a, b"reset and started")
        os.write(master_fd_3, b"/version\n")
        readable, _, _ = select.select([master_fd_3], [], [], 3)
        assert readable, "reset runtime serial listener returned no response"
        runtime_serial_response = os.read(master_fd_3, 8192)
        assert EXPECTED_VERSION in runtime_serial_response, runtime_serial_response
        print("RUNTIME_LISTENER_ADD_STOP_RESET=PASS")

        # UNIX socket listener.
        unix_client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        unix_client.settimeout(3)
        unix_client.connect(unix_path)
        unix_client.sendall(b"/listeners\n")
        unix_response = recv_stream_until(unix_client, b"AID>")
        assert b"udp-encrypted" in unix_response and b"serial-test" in unix_response, unix_response
        assert b"local-secondary" in unix_response and b"serial-secondary" in unix_response, unix_response
        assert b"udp-conflict" in unix_response and b"DOWN" in unix_response, unix_response
        unix_client.close()
        unix_client_2 = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        unix_client_2.settimeout(3)
        unix_client_2.connect(unix_path_2)
        unix_client_2.sendall(b"/status\n")
        unix_response_2 = recv_stream_until(unix_client_2, b"AID>")
        assert b"Provider:" in unix_response_2, unix_response_2
        unix_client_2.close()
        print("MULTIPLE_UNIX_SOCKETS_AND_PARTIAL_STARTUP=PASS")

        # Two PTYs exercise two independent serial device listeners without hardware.
        os.write(master_fd, b"/status\n")
        readable, _, _ = select.select([master_fd], [], [], 3)
        assert readable, "serial listener returned no response"
        serial_response = os.read(master_fd, 8192)
        assert b"Provider:" in serial_response, serial_response
        os.write(master_fd_2, b"/status\n")
        readable, _, _ = select.select([master_fd_2], [], [], 3)
        assert readable, "second serial listener returned no response"
        serial_response_2 = os.read(master_fd_2, 8192)
        assert b"Provider:" in serial_response_2, serial_response_2
        print("MULTIPLE_SERIAL_LISTENERS=PASS")

        # Legacy AID1 encrypted UDP framing and key behavior remain interoperable.
        if ENCRYPTED_CLIENT:
            result = subprocess.run([ENCRYPTED_CLIENT, str(ports[2]), MASTER_KEY, EXPECTED_VERSION.decode()], stdout=subprocess.PIPE, stderr=subprocess.PIPE, universal_newlines=True, timeout=5)
            if result.returncode != 0:
                raise AssertionError(f"encrypted UDP helper failed: {result.stdout} {result.stderr}")
            print(result.stdout.strip())

        # Ten independent client sessions, with a hard limit of eight provider calls.
        clients = []
        for index in range(10):
            client = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            client.settimeout(8)
            client.sendto(f"please echo test-token-{index}".encode(), ("127.0.0.1", ports[0]))
            clients.append((index, client))
        for index, client in clients:
            response = recv_udp(client, f"reply:test-token-{index}".encode(), timeout=8)
            client.close()
        assert max_active_requests <= 8, f"provider concurrency exceeded 8: {max_active_requests}"
        assert max_active_requests >= 2, f"requests did not overlap; peak={max_active_requests}"
        print(f"AI_CONCURRENCY_LIMIT=PASS (peak provider calls: {max_active_requests}/8)")

        # A burst on one session must be bounded instead of growing its queue forever.
        burst_client = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        burst_client.settimeout(8)
        for index in range(20):
            burst_client.sendto(f"please echo burst-token-{index}".encode(), ("127.0.0.1", ports[0]))
        burst_responses = []
        burst_deadline = time.time() + 8
        last_response_at = time.time()
        while time.time() < burst_deadline and len(burst_responses) < 20:
            readable, _, _ = select.select([burst_client], [], [], 0.5)
            if readable:
                response, _ = burst_client.recvfrom(65535)
                burst_responses.append(response)
                last_response_at = time.time()
            elif burst_responses and time.time() - last_response_at > 0.75:
                break
        burst_client.close()
        assert any(b"request queue full" in response for response in burst_responses), burst_responses
        assert len(burst_responses) >= 9, f"too few queue responses: {len(burst_responses)}"
        print("BOUNDED_REQUEST_QUEUE=PASS")
        print("MULTI_LISTENER_INTEGRATION=PASS")
    finally:
        udp_a.close()
        udp_b.close()
        daemon.send_signal(signal.SIGTERM)
        try:
            daemon.wait(timeout=5)
        except subprocess.TimeoutExpired:
            daemon.kill()
            daemon.wait()
        logs = daemon.stdout.read()
        if daemon.returncode not in (0, -signal.SIGTERM):
            print(logs)
            raise AssertionError(f"daemon exit code {daemon.returncode}")
        provider.shutdown()
        provider.server_close()
        os.close(master_fd)
        os.close(slave_fd)
        os.close(master_fd_2)
        os.close(slave_fd_2)
        os.close(master_fd_3)
        os.close(slave_fd_3)
        for socket_path in (unix_path, unix_path_2, os.path.join(temporary_directory, "runtime.sock")):
            try:
                os.unlink(socket_path)
            except FileNotFoundError:
                pass
        try:
            os.unlink(config_path)
            os.unlink(legacy_config)
            os.rmdir(temporary_directory)
        except OSError:
            pass

if __name__ == "__main__":
    main()
