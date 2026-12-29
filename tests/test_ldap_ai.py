#!/usr/bin/env python3
"""End-to-end LDAP read opt-in, mocked Gemini/OpenAI, real daemon/libldap/AID1."""
import contextlib
import json
import os
from pathlib import Path
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer
from test_ldap_plugin import (Aid1, BASE, ENTRY, LOOKUP, QUERIES, WRITER, WRITE_BASE, WRITES, ERRORS as LDAP_ERRORS,
                              Directory, LDAPServer, certificate, independent_config,
                              free_udp_port, can_unix)

DAEMON, MODULE, CRYPTO, FIXTURE = map(lambda value: Path(value).resolve(), sys.argv[1:5])
ERRORS = []
WAITING = threading.Event()
CONTINUE = threading.Event()


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            output = self.answer(body)
            payload = json.dumps(output).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            ERRORS.append(repr(error))
            self.send_error(500)

    def answer(self, body):
        gemini = "contents" in body
        messages = body["contents"] if gemini else body["messages"]
        original = messages[0]["parts"][0]["text"] if gemini else messages[1]["content"]
        prompt = original.split("User request:\n")[-1]
        declarations = ([item["name"] for group in body.get("tools", [])
                         for item in group["functionDeclarations"]] if gemini else
                        [item["function"]["name"] for item in body.get("tools", [])])
        assert "no_policy" not in declarations
        assert "ldap_write" not in declarations
        initial = len(messages) == (1 if gemini else 2)

        def answer(text):
            if gemini:
                return {"candidates":[{"content":{"role":"model","parts":[{"text":text}]},
                                       "finishReason":"STOP"}]}
            return {"choices":[{"message":{"role":"assistant","content":text},"finish_reason":"stop"}]}

        if prompt == "global off":
            assert not declarations
            return answer("tools globally off")
        if prompt == "probe history":
            assert ENTRY.decode() not in original and "private LDAP answer" not in original
            assert "ldap_read" not in declarations
            return answer("history clean")
        if prompt == "queued before enable":
            assert "ldap_read" not in declarations
            return answer("queue denied")
        if prompt == "hold user mode":
            assert "ldap_read" not in declarations
            WAITING.set()
            assert CONTINUE.wait(8)
            return answer("held user response")
        allowed = prompt in ("read allowed", "read invalid", "read revoke", "read reenable", "read disable plugin")
        assert ("ldap_read" in declarations) == allowed, (prompt, declarations)
        assert "public_read" in declarations
        if initial:
            if prompt in ("read revoke", "read reenable", "read disable plugin"):
                WAITING.set()
                assert CONTINUE.wait(8)
            args = {"action":"search", "dn":"OU=Users", "filter":"(cn=Alice)"}
            if prompt == "read invalid":
                args = {"action":"modify", "dn":"OU=Users"}
            if gemini:
                return {"candidates":[{"content":{"role":"model","parts":[
                    {"functionCall":{"name":"ldap_read", "args":args, "id":"ldap-1"}}]},
                    "finishReason":"STOP"}]}
            return {"choices":[{"message":{"role":"assistant","content":None,
                    "tool_calls":[{"id":"ldap-1","type":"function","function":{
                        "name":"ldap_read","arguments":json.dumps(args)}}]},
                    "finish_reason":"tool_calls"}]}
        result = (messages[-1]["parts"][0]["functionResponse"]["response"] if gemini else
                  json.loads(messages[-1]["content"]))
        if prompt == "read allowed":
            assert ENTRY.decode() in result["output"], result
            return answer("private LDAP answer " + ENTRY.decode())
        assert "error" in result and ENTRY.decode() not in result["error"], result
        return answer("read denied")


@contextlib.contextmanager
def daemon(root, directory, provider, provider_name, allow_ai, allow_udp, global_tools, system):
    plugin_dir = root / "plugins"
    plugin_dir.mkdir(mode=0o700, exist_ok=True)
    shutil.copyfile(MODULE, plugin_dir / "ldap.so")
    shutil.copyfile(FIXTURE, plugin_dir / "fixture.so")
    port, secure = free_udp_port(), free_udp_port()
    while port == secure:
        secure = free_udp_port()
    hash_value = subprocess.check_output([str(DAEMON.with_name("aid-keygen")),
                                          "--enable-password", "local-password"]).decode().strip()
    plugin_config = root / "plugin.conf"
    plugin_config.touch(mode=0o600)
    plugin_config.write_text(("USE_SYSTEM_LDAP=Yes\n" if system else independent_config(root, directory)) +
                             ("ALLOW_AI_READ=Yes\n" if allow_ai else "") +
                             ("ALLOW_ENCRYPTED_UDP=Yes\n" if allow_udp else "") +
                             ("ALLOW_WRITE=Yes\nwrite_base_dn={}\nwrite_bind_dn={}\n"
                              "write_password=write-fixture-password\n").format(
                                  WRITE_BASE.decode(), WRITER.decode()))
    config = root / "aid.conf"
    config.write_text("""foreground=true
provider={}
model=test
provider_base_url=http://127.0.0.1:{}/{}
provider_endpoint=chat/completions
api_key=fixture
ai_retry_enabled=false
auto_chunk_enabled=false
master_key=fixture
enable_password_hash={}
plugins_enabled=true
ai_tools_enabled={}
plugin_directory={}
{}[listener:udp]
type=udp
bind=127.0.0.1
port={}
encryption=false
[listener:secure]
type=udp
bind=127.0.0.1
port={}
encryption=true
""".format(provider_name, provider.server_address[1], "v1beta" if provider_name == "gemini" else "v1",
           hash_value, str(global_tools).lower(), plugin_dir,
           ("[ldap]\nenabled=true\nserver_uri=ldap://127.0.0.1:{}/\nbase_dn={}\n"
            "lookup_bind_dn={}\nlookup_password=fixture-password\nca_file={}\n"
            "required_group=aid-admins\nusername_attribute=uid\nuser_scope=sub\n"
            "group_scope=sub\ntimeout_seconds=3\nallow_legacy_encrypted=true\n").format(
                directory.server_address[1], BASE.decode(), LOOKUP.decode(), root / "cert.pem") if system else "",
           port, secure))
    sock_path = root / "aid.sock"
    if can_unix():
        with config.open("a") as file:
            file.write("[listener:unix]\ntype=unix\npath={}\nencryption=false\n".format(sock_path))
    environment = {key: value for key,value in os.environ.items() if not key.startswith("AID_")}
    environment["AID_LDAP_PLUGIN_CONFIG"] = str(plugin_config)
    log_path = root / "daemon-ai.log"
    with log_path.open("w+") as log:
        process = subprocess.Popen([str(DAEMON), "-c", str(config)], env=environment, stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 6
            while "session manager ready" not in log_path.read_text():
                assert time.monotonic() < deadline and process.poll() is None, log_path.read_text()
                time.sleep(.05)
            yield port, secure, sock_path
        finally:
            CONTINUE.set()
            process.terminate()
            process.wait(timeout=10)
            if sys.exc_info()[0] or process.returncode:
                print(log_path.read_text())
            assert process.returncode == 0
            assert ENTRY.decode() not in log_path.read_text()


def exercise(root, directory, mock, provider_name, allow_ai, allow_udp, global_tools=True, system=False):
    crypto = Aid1(CRYPTO)
    with daemon(root, directory, mock, provider_name, allow_ai, allow_udp, global_tools, system) as ports:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
            client.bind(("127.0.0.1", 0))
            client.settimeout(10)
            client.connect(("127.0.0.1", ports[0]))

            def send(message, encrypted=True):
                data = message.encode()
                client.send(crypto.apply("aid_transport_encrypt", data) if encrypted else data)

            def receive(expected, encrypted=True):
                response = client.recv(65535)
                if encrypted:
                    assert response.startswith(b"AID1:")
                    response = crypto.apply("aid_transport_decrypt", response)
                assert expected.encode() in response, (expected, response[:300])
                return response

            def request(message, expected, encrypted=True):
                send(message, encrypted)
                return receive(expected, encrypted)

            def enable():
                if system:
                    request("/enable", "Username:")
                    request("/auth username alice", "Password:")
                    request("/auth password user-password", "Privileged mode enabled")
                else:
                    request("/enable local-password", "Privileged mode enabled")

            if not system:
                request("/enable local-password", "Privileged mode enabled", False)
                before = len(QUERIES)
                request("read forbidden" if global_tools else "global off",
                        "read denied" if global_tools else "tools globally off", False)
                assert len(QUERIES) == before
            client.connect(("127.0.0.1", ports[1]))
            before = len(QUERIES)
            request("read forbidden" if global_tools else "global off",
                    "read denied" if global_tools else "tools globally off")
            assert len(QUERIES) == before
            enable()
            request("/ldap_read {}", "not user-callable")
            before = len(QUERIES)
            if not global_tools:
                request("global off", "tools globally off")
            elif not (allow_ai and allow_udp):
                request("read forbidden", "read denied")
            else:
                request("read allowed", "private LDAP answer")
                assert len(QUERIES) == before + 1 and QUERIES[-1][0] == b"OU=Users," + BASE
                before = len(QUERIES)
                request("read invalid", "read denied")
                for prompt in ("read revoke", "read reenable", "read disable plugin"):
                    if system and prompt == "read reenable":
                        continue  # LDAP auth intentionally refuses enable while busy.
                    WAITING.clear()
                    CONTINUE.clear()
                    send(prompt)
                    assert WAITING.wait(6)
                    if prompt == "read disable plugin":
                        request("/plugins disable ldap", "disabled")
                    else:
                        request("/disable", "User mode")
                        if prompt == "read reenable":
                            enable()
                    CONTINUE.set()
                    receive("read denied" if prompt == "read disable plugin" else "response discarded")
                    assert len(QUERIES) == before
                    if prompt == "read disable plugin":
                        request("/plugins enable ldap", "enabled")
                    elif prompt == "read revoke":
                        enable()
                        before = len(QUERIES)  # Directory authentication itself performs searches.
            assert len(QUERIES) == before
            request("/disable", "User mode")
            if global_tools:
                request("probe history", "history clean")
            if not system and global_tools and allow_ai and allow_udp:
                WAITING.clear(); CONTINUE.clear()
                send("hold user mode")
                assert WAITING.wait(6)
                send("queued before enable")
                # Synchronize with daemon processing the pending datagram.
                request("/session", "Queued requests: 1")
                enable()
                CONTINUE.set()
                receive("held user response")
                receive("queue denied")
        if can_unix() and allow_ai and not system and global_tools:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(10)
                client.connect(str(ports[2]))
                def line(message, expected):
                    client.sendall((message+"\n").encode())
                    output = b""
                    while expected not in output:
                        packet = client.recv(8192)
                        assert packet
                        output += packet
                line("/enable local-password", b"AID#")
                line("read allowed", b"private LDAP answer")
    assert not ERRORS, ERRORS
    print("LDAP AI provider={} opt-in={} UDP={} global={} system={}: PASS".format(
        provider_name, allow_ai, allow_udp, global_tools, system))


def main():
    with tempfile.TemporaryDirectory(prefix="aid-ldap-ai-") as temp:
        root = Path(temp)
        certificate(root, "cert")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(str(root / "cert.pem"), str(root / "cert.key"))
        with LDAPServer(("127.0.0.1", 0), Directory) as directory, ThreadingHTTPServer(("127.0.0.1", 0), Provider) as mock:
            directory.tls = tls
            directory.starttls = True
            directory.active_directory = True
            threading.Thread(target=directory.serve_forever, daemon=True).start()
            threading.Thread(target=mock.serve_forever, daemon=True).start()
            for provider_name in ("gemini", "GPT"):
                exercise(root, directory, mock, provider_name, False, True)
                exercise(root, directory, mock, provider_name, True, False)
                exercise(root, directory, mock, provider_name, True, True, global_tools=False)
                exercise(root, directory, mock, provider_name, True, True)
            if os.environ.get("AID_TEST_NO_SYSTEM_LDAP") != "1":
                exercise(root, directory, mock, "gemini", True, True, system=True)
            directory.shutdown()
            mock.shutdown()
    assert not WRITES, WRITES
    assert not LDAP_ERRORS, LDAP_ERRORS
    assert not ERRORS, ERRORS
    print("LDAP AI disclosure, scoped read-only queries, privilege generations, no history, provider and policy separation: PASS")


if __name__ == "__main__":
    main()
