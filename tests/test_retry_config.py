#!/usr/bin/env python3
"""Exercise all retry configuration paths without external provider calls."""
import os
import pathlib
import socket
import subprocess
import sys
import tempfile
import time


daemon = pathlib.Path(sys.argv[1]).resolve()
keygen = pathlib.Path(sys.argv[2]).resolve()
environment = {key: value for key, value in os.environ.items() if not key.startswith("AID_")}
invalid_values = ("", "-1", "2147483647", "2147483648", "4294967296",
                  "9999999999999999999999999999999999", "3x", "1 2", "3.5", "0x10")
settings = (
    ("ai_retry_max_retries", "--retries", "AID_RETRIES", "retry.max", 100),
    ("ai_retry_delay_sec", "--retry-delay", "AID_RETRY_DELAY", "retry.delay", 3600),
)

with tempfile.TemporaryDirectory(prefix="aid-retry-test-") as temporary:
    root = pathlib.Path(temporary)
    config = root / "aid.conf"
    baseline = ("foreground=true\nplugins_enabled=false\nencryption_enabled=false\n"
                "ai_retry_enabled=true\nio_type=udp\nudp_bind_address=127.0.0.1\n")

    def dump(config_contents=baseline, options=(), overrides=None):
        config.write_text(config_contents)
        env = dict(environment)
        env.update(overrides or {})
        return subprocess.run([str(daemon), "-c", str(config), "--dump-config", *options],
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True, timeout=10)

    def accepted(result, expected):
        assert result.returncode == 0 and expected in result.stdout.splitlines(), result

    def rejected(result, setting, maximum):
        assert result.returncode != 0, result
        assert setting in result.stderr and "0-{}".format(maximum) in result.stderr, result

    for key, switch, env_key, output_key, maximum in settings:
        for value in invalid_values + (str(maximum + 1),):
            rejected(dump(baseline + "{}={}\n".format(key, value)), key, maximum)
            rejected(dump(options=(switch + "=" + value,)), switch, maximum)
            rejected(dump(overrides={env_key: value}), env_key, maximum)
        for value in ("0", str(maximum)):
            expected = "{}={}".format(output_key, value)
            accepted(dump(baseline + "{}={}\n".format(key, value)), expected)
            accepted(dump(options=(switch, value)), expected)
            accepted(dump(overrides={env_key: value}), expected)
        result = dump(options=(switch,))
        assert result.returncode != 0 and switch in result.stderr, result
        accepted(dump(baseline + "{}=1\n".format(key),
                      options=(switch, "2"), overrides={env_key: "3"}),
                 output_key + "=3")

    print("Retry configuration, CLI, environment, bounds, malformed numbers and precedence: PASS")

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    password_hash = subprocess.check_output(
        [str(keygen), "--enable-password", "retry-test"], universal_newlines=True).strip()
    config.write_text(baseline + "api_key=test-only\n"
                      "enable_password_hash={}\n".format(password_hash)
                      + "pid_file={}\nlog_file={}\n".format(root / "aid.pid", root / "aid.log")
                      + "[listener:plain]\ntype=udp\nbind=127.0.0.1\nport={}\nencryption=false\n".format(port))
    process = subprocess.Popen([str(daemon), "-c", str(config)], env=environment,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            client.connect(("127.0.0.1", port))
            client.settimeout(0.25)
            for _ in range(80):
                try:
                    client.send(b"/version")
                    if b"AID " in client.recv(65535):
                        break
                except (socket.timeout, ConnectionRefusedError):
                    assert process.poll() is None, "daemon exited"
                    time.sleep(0.05)
            else:
                raise AssertionError("daemon did not start")
            client.settimeout(3)

            def request(message):
                client.send(message.encode())
                return client.recv(65535).decode()

            assert "Insufficient privilege" in request("/ai retry max 5")
            assert "Privileged mode enabled" in request("/enable retry-test")
            assert "max set to 100" in request("/ai retry max 100")
            assert "delay set to 3600" in request("/ai retry delay 3600")
            for command, maximum, expected, status in (
                ("/ai retry max", 100, "Invalid retry count", "Max retries: 100"),
                ("/ai retry delay", 3600, "Invalid retry delay", "Base delay: 3600 seconds"),
            ):
                for value in invalid_values + (str(maximum + 1),):
                    assert expected in request(command + " " + value), (command, value)
                    assert status in request("/ai retry status")
            assert "max set to 0" in request("/ai retry max 0")
            assert "delay set to 0" in request("/ai retry delay 0")
            assert "disabled" in request("/ai retry off")
            assert "AI Retry: disabled" in request("/ai retry status")
            assert "enabled" in request("/ai retry on")
            assert "AI Retry: enabled" in request("/ai retry status")
            assert "User mode" in request("/disable")
            assert "Insufficient privilege" in request("/ai retry delay 1")
        print("Retry privileged EXEC, invalid input preserves values, toggles and status: PASS")
    finally:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
