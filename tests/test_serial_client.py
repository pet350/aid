#!/usr/bin/env python3
"""Real daemon + text client over a PTY null-modem relay; no AI API traffic."""
import os
from pathlib import Path
import pty
import select
import subprocess
import sys
import tempfile
import threading
import time
import tty

DAEMON = str(Path(sys.argv[1]).resolve())
CLIENT = str(Path(sys.argv[2]).resolve())
CRYPTO = str(Path(sys.argv[3]).resolve())
KEYGEN = str(Path(DAEMON).with_name("aid-keygen"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "clients/aid-text-client/tests"))
sys.argv = [sys.argv[0], CLIENT, CRYPTO]
from test_client import Terminal, ENV, KEY, PASSWORD  # noqa: E402


def run_mode(encrypted):
    server_master, server_slave = pty.openpty()
    client_master, client_slave = pty.openpty()
    tty.setraw(server_slave)
    tty.setraw(client_slave)
    server_device = os.ttyname(server_slave)
    client_device = os.ttyname(client_slave)
    stop = threading.Event()
    captured = [bytearray(), bytearray()]
    errors = []

    def relay():
        mapping = {client_master: (server_master, 0), server_master: (client_master, 1)}
        try:
            while not stop.is_set():
                ready, _, _ = select.select(list(mapping), [], [], .05)
                for source in ready:
                    data = os.read(source, 4096)
                    if not data:
                        continue
                    destination, index = mapping[source]
                    captured[index].extend(data)
                    while data:
                        count = os.write(destination, data)
                        data = data[count:]
        except Exception as exc:
            errors.append(exc)

    thread = threading.Thread(target=relay, daemon=True)
    with tempfile.TemporaryDirectory(prefix="aid-serial-client-") as directory:
        config = Path(directory) / "aid.conf"
        clean_env = {k: v for k, v in os.environ.items() if not k.startswith("AID_")}
        enable_hash = subprocess.check_output([KEYGEN, "--enable-password", PASSWORD.decode()],
                                              env=clean_env).decode().strip()
        config.write_text(f"""foreground=true
provider=openai
model=fixture
provider_base_url=http://127.0.0.1:1
api_key=test
master_key={KEY.decode()}
enable_password_hash={enable_hash}
plugins_enabled=false
pid_file={directory}/aid.pid
log_file={directory}/aid.log
[listener:serial-test]
type=serial
enabled=true
device={server_device}
baud=115200
data_bits=8
stop_bits=1
parity=none
encryption={'true' if encrypted else 'false'}
terminator=\\n
response_terminator=\\n
""")
        daemon_log = Path(directory) / "daemon.log"
        with daemon_log.open("wb") as out:
            daemon = subprocess.Popen([DAEMON, "-c", str(config)], stdout=out,
                                      stderr=subprocess.STDOUT, env=clean_env)
        thread.start()
        try:
            deadline = time.monotonic() + 5
            while b"session manager ready" not in daemon_log.read_bytes().lower():
                assert daemon.poll() is None, daemon_log.read_text(errors="replace")
                assert time.monotonic() < deadline, daemon_log.read_text(errors="replace")
                time.sleep(.05)
            args = ["--serial", client_device, "--baud", "115200", "--data-bits", "8",
                    "--stop-bits", "1", "--parity", "none", "--timeout", "4", "--no-color",
                    "--encrypt" if encrypted else "--no-encrypt"]
            for extra in (["--host", "localhost"], ["--memory"], ["--download-dir", directory]):
                result = subprocess.run([CLIENT] + args + extra, env=ENV,
                                        capture_output=True, timeout=6)
                assert result.returncode != 0, result.stdout
            with Terminal(args) as terminal:
                terminal.expect(b"AID> ")
                terminal.send(b"/version\r")
                terminal.expect(b"AID 0.")
                terminal.expect(b"AID> ")
                terminal.send(b"/help\r")
                terminal.expect(b"LOCAL TEXT CLIENT COMMANDS")
                terminal.expect(b"AID> ")
                terminal.send(b"/enable\r")
                terminal.expect(b"Refusing to send credentials" if not encrypted else b"explicitly allow legacy authentication")
                terminal.expect(b"AID> ")
                terminal.finish()
            if encrypted:
                with Terminal(args + ["--allow-legacy-ldap"]) as terminal:
                    terminal.expect(b"AID> ")
                    terminal.send(b"/enable\r")
                    terminal.expect(b"Password: ")
                    terminal.send(PASSWORD + b"\r")
                    terminal.expect(b"Privileged mode enabled.")
                    terminal.expect(b"AID# ")
                    # An unclean client exit leaves a physical listener session.
                    terminal.process.kill()
                    terminal.process.wait(timeout=3)
                with Terminal(args + ["--allow-legacy-ldap"]) as terminal:
                    terminal.expect(b"AID> ")
                    terminal.send(b"/enable\r")
                    # The client startup reset must have revoked old privileges.
                    terminal.expect(b"Password: ")
                    terminal.send(PASSWORD + b"\r")
                    terminal.expect(b"Privileged mode enabled.")
                    terminal.expect(b"AID# ")
                    terminal.finish()  # /disable and acknowledged logout
            frames = bytes(captured[0]).splitlines()
            if encrypted:
                assert frames and all(frame.startswith(b"AID1:") for frame in frames)
                assert b"/enable" not in captured[0] and PASSWORD not in captured[0]
                assert all(frame.startswith(b"AID1:") for frame in bytes(captured[1]).splitlines())
            else:
                assert b"/disable" in frames and b"/session memory clear" in frames
                assert b"/help" in frames and not any(frame.startswith(b"/enable") for frame in frames)
            assert not errors, errors
            print("Real AID serial {} client, options, reset and permissions: PASS".format(
                "AID1 + privilege reset/logout" if encrypted else "plaintext"))
        finally:
            stop.set()
            daemon.terminate()
            try:
                daemon.wait(timeout=5)
            except subprocess.TimeoutExpired:
                daemon.kill()
                daemon.wait()
            thread.join(timeout=2)
            for descriptor in (server_master, server_slave, client_master, client_slave):
                os.close(descriptor)


if __name__ == "__main__":
    run_mode(False)
    run_mode(True)
