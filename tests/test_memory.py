#!/usr/bin/env python3
"""Exercise real daemon and text client against a local provider, no API key needed."""
import base64
import fcntl
import re
import uuid
import pty
import select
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
FILE_ENV = dict(ENV, AID_MEMORY_KEY="fixture-only-storage-passphrase")
ENCRYPTED_MAGIC = b"AID-MEMORY-ENC 3\n"
PROMPTS = []
KEY = "local-test-key"
SUMMARY_STARTED = threading.Event()
SUMMARY_RELEASE = threading.Event()

class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        prompt = body["messages"][-1]["content"]
        PROMPTS.append(prompt)
        status = 200
        if prompt.startswith("AID_MEMORY_SUMMARY_V1"):
            assert not body.get("tools"), body
            if "clear-race-case" in prompt:
                SUMMARY_STARTED.set()
                assert SUMMARY_RELEASE.wait(5)
                content = "This summary must not be restored after clear."
            elif "bad-summary-case" in prompt:
                status, content = 503, "temporary summary failure"
            elif "oversized-summary-case" in prompt:
                content = "x" * 9000
            else:
                content = "Compact summary: " + ("fixture-label-cobalt" if "fixture-label-cobalt" in prompt else "earlier chat")
        else:
            current = prompt.rsplit("User request:\n", 1)[-1]
            content = "reply:" + current[:40]
        response = json.dumps({"choices": [{"message": {"content": content}}]}).encode()
        self.send_response(status)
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
        dump = subprocess.run([DAEMON, "-c", str(config), "--memory-summary-enabled", "true",
                               "--memory-summary-threshold", "16", "--dump-config"],
                              env=dict(ENV, AID_MEMORY_SUMMARY_THRESHOLD="12"), stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, universal_newlines=True, timeout=10)
        assert dump.returncode == 0 and "memory.summary.enabled=true" in dump.stdout
        assert "memory.summary.threshold=12" in dump.stdout
        for option, value in (("--memory-summary-max", "8193"), ("--memory-summary-threshold", "1"),
                              ("--memory-summary-enabled", "maybe")):
            assert subprocess.run([DAEMON, "-c", str(config), option, value, "--dump-config"],
                                  env=ENV, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10).returncode != 0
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
            def run_client(lines, extra=(), environment=FILE_ENV):
                return subprocess.run(options + list(extra), input=lines, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      universal_newlines=True, env=environment, timeout=30)
            initial = run_client("persistent-inventory-fact\n/memory uuid\n/quit\n")
            assert initial.returncode == 0, initial.stderr
            conversation_uuid = re.search(r"Conversation UUID: ([0-9a-f-]+)", initial.stdout).group(1)
            assert uuid.UUID(conversation_uuid).version == 4
            assert (saved.stat().st_mode & 0o777) == 0o600
            original = saved.read_bytes()
            assert original.startswith(ENCRYPTED_MAGIC) and b"persistent-inventory-fact" not in original
            result = run_client("remember the fact?\n/memory uuid\n/quit\n")
            assert result.returncode == 0 and conversation_uuid in result.stdout
            assert "persistent-inventory-fact" in PROMPTS[-1]
            assert saved.read_bytes() != original  # new salt/nonce
            original = saved.read_bytes()
            assert run_client("/quit\n", environment=dict(FILE_ENV, AID_MEMORY_KEY="wrong-key")).returncode != 0
            assert saved.read_bytes() == original
            # Authenticated envelope: magic, salt, nonce, ciphertext and tag.
            for offset in (0, len(ENCRYPTED_MAGIC), len(ENCRYPTED_MAGIC) + 16, len(ENCRYPTED_MAGIC) + 28, len(original) - 1):
                corrupt = bytearray(original)
                corrupt[offset] ^= 1
                saved.write_bytes(corrupt)
                assert run_client("/quit\n").returncode != 0, offset
                assert saved.read_bytes() == corrupt
            saved.write_bytes(original)
            with open(str(saved) + ".lock", "r+b") as lock:
                fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                assert run_client("/quit\n").returncode != 0
                assert saved.read_bytes() == original
            # Existing v1/v2 plaintext only imports with explicit migration.
            legacy_turn = b"USER:\nlegacy-fixture\nASSISTANT:\nack\n"
            for legacy in (b"AID-MEMORY-FILE 1\n" + str(len(legacy_turn)).encode() + b"\n" + legacy_turn,
                           b"AID-MEMORY-FILE 2\nN 1\nT " + str(len(legacy_turn)).encode() + b"\n" + legacy_turn):
                saved.write_bytes(legacy)
                assert run_client("/quit\n").returncode != 0
                assert saved.read_bytes() == legacy
                result = run_client("find legacy fixture\n/quit\n", ("--memory-import-legacy",))
                assert result.returncode == 0, result.stderr
                assert "legacy-fixture" in PROMPTS[-1]
                assert saved.read_bytes().startswith(ENCRYPTED_MAGIC) and b"legacy-fixture" not in saved.read_bytes()
            original = saved.read_bytes()
            saved.chmod(0o644)
            assert run_client("/quit\n").returncode != 0
            assert saved.read_bytes() == original
            saved.chmod(0o600)
            assert run_client("/memory clear\n/quit\n").returncode == 0
            assert saved.read_bytes().startswith(ENCRYPTED_MAGIC)
            result = run_client("/memory status\n/quit\n")
            assert result.returncode == 0 and "Turns: 0/500" in result.stdout
            saved.write_bytes(b"broken memory file")
            assert run_client("/quit\n").returncode != 0
            assert saved.read_bytes() == b"broken memory file"
            # Enable summary explicitly and verify compacted history stays useful.
            with connection(plain) as admin, connection(plain) as chat, connection(plain) as isolated:
                assert "Insufficient privilege" in request(chat, "/session memory set summary-enabled true")
                assert "Summary: disabled" in request(chat, "/session memory")
                assert "Privileged mode enabled" in request(admin, "/enable test-only")
                request(admin, "/session memory set turns 6")
                request(admin, "/session memory set bytes 8192")
                request(admin, "/session memory set summary-threshold 4")
                assert "Summary: enabled" in request(admin, "/session memory set summary-enabled true")
                assert "Usage" in request(admin, "/session memory set summary-bytes 9000")
                before = len(PROMPTS)
                for utterance in ("fixture-label-cobalt", "inventory topic", "third turn", "fourth turn", "fifth turn"):
                    assert "reply:" in request(chat, utterance)
                assert len(PROMPTS) == before + 6, PROMPTS[before:]
                assert PROMPTS[-2].startswith("AID_MEMORY_SUMMARY_V1")
                assert "fixture-label-cobalt" in PROMPTS[-2] and "fourth turn" not in PROMPTS[-2]
                assert "Compact summary: fixture-label-cobalt" in PROMPTS[-1]
                assert "USER:\nfixture-label-cobalt" not in PROMPTS[-1] and "fourth turn" in PROMPTS[-1]
                assert "compacted turns: 2" in request(chat, "/session memory")
                assert "fixture-label-cobalt" in request(chat, "/session memory summary")
                request(isolated, "isolated session")
                assert "fixture-label-cobalt" not in PROMPTS[-1]
                request(chat, "/session memory clear")
                assert "No conversation summary" in request(chat, "/session memory summary")
                # The wire summary request is never accepted on plaintext UDP.
                wire = "/memory-summarize-v1 " + base64.b64encode(b"private-text").decode() + " summarize"
                assert "Invalid memory request" in request(chat, wire)
                for marker in ("bad-summary-case", "oversized-summary-case"):
                    request(chat, "/session memory clear")
                    for utterance in (marker, "second", "third", "fourth"):
                        request(chat, utterance)
                    before = len(PROMPTS)
                    assert "reply:fifth" in request(chat, "fifth")
                    assert len(PROMPTS) == before + 2, PROMPTS[before:]
                    assert marker in PROMPTS[-1]  # failed compact: original turns retained
                    assert "No conversation summary" in request(chat, "/session memory summary")
                    assert "reply:sixth" in request(chat, "sixth")
                    assert len(PROMPTS) == before + 3  # failure cooldown, no repeated call
                # Clearing while the provider is summarizing must invalidate
                # its result AND the in-flight turn's subsequent append.
                request(chat, "/session memory clear")
                for utterance in ("clear-race-case", "second", "third", "fourth"):
                    request(chat, utterance)
                chat.send(b"fifth")
                try:
                    assert SUMMARY_STARTED.wait(4)
                    assert "cleared" in request(chat, "/session memory clear")
                finally:
                    SUMMARY_RELEASE.set()
                assert "reply:fifth" in chat.recv(65535).decode()
                assert "No conversation summary" in request(chat, "/session memory summary")
                assert "Turns: 0/6" in request(chat, "/session memory")
                assert "clear-race-case" not in PROMPTS[-1]
                # Privileged chat must not enter a summarization request.
                request(chat, "/session memory clear")
                request(chat, "/enable test-only")
                request(chat, "privileged-only-text")
                request(chat, "/disable")
                before = len(PROMPTS)
                for utterance in ("ordinary-1", "ordinary-2", "ordinary-3", "ordinary-4"):
                    request(chat, utterance)
                assert len(PROMPTS) == before + 4
                request(admin, "/session memory set summary-enabled false")
                assert "Summary: disabled" in request(chat, "/session memory")
                request(admin, "/session memory set summary-enabled true")

            remembered = Path(temp) / "facts.memory"
            extended = [CLIENT, "--host", "127.0.0.1", "--port", str(encrypted),
                        "--encrypt", "--key", KEY, "--memory-file", str(remembered), "--no-color", "--timeout", "5"]
            def facts_client(lines, extra=()):
                return subprocess.run(extended + list(extra), input=lines, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, universal_newlines=True, env=FILE_ENV, timeout=30)
            before = len(PROMPTS)
            result = facts_client("/memory remember Sample inventory label is cobalt\n"
                                  "fixture-label-cobalt\nnext-turn\n/memory summarize\n/memory summary\n"
                                  "/memory search inventory\nwhat is the inventory label?\n/quit\n")
            assert result.returncode == 0, result.stderr
            assert "Remembered fact 1" in result.stdout and "Summarized 1 older turns" in result.stdout, result.stdout
            assert "Compact summary: fixture-label-cobalt" in result.stdout and "Fact 1" in result.stdout
            assert "Remembered user fact: Sample inventory label" in PROMPTS[-1]
            assert "Compact summary: fixture-label-cobalt" in PROMPTS[-1]
            assert "USER:\nfixture-label-cobalt" not in PROMPTS[-1]
            assert len(PROMPTS) == before + 4
            assert remembered.read_bytes().startswith(ENCRYPTED_MAGIC)
            assert b"Sample inventory label" not in remembered.read_bytes()
            assert b"Compact summary" not in remembered.read_bytes()
            result = facts_client("/memory facts\n/memory summary\nresume-inventory\n/memory forget 1\n"
                                  "/memory remember Sample container is rectangular\n/quit\n")
            assert result.returncode == 0 and "Remembered fact 2" in result.stdout, result
            assert "Sample inventory label" in PROMPTS[-1] and "Compact summary" in PROMPTS[-1]
            result = facts_client("/memory facts\n/quit\n")
            assert "Fact 2: Sample container is rectangular" in result.stdout and "Fact 1:" not in result.stdout
            original = remembered.read_bytes()
            remembered.write_bytes(b"AID-MEMORY-FILE 2\nN 2\nF 1 10\ntruncated")
            assert facts_client("/quit\n").returncode != 0
            remembered.write_bytes(original)
            assert facts_client("/memory clear\n/quit\n").returncode == 0
            assert remembered.read_bytes().startswith(ENCRYPTED_MAGIC)
            assert "No matching facts" in facts_client("/memory facts\n/quit\n").stdout
            before = len(PROMPTS)
            result = facts_client("fixture-label-cobalt\nsecond\nthird\nfourth\nfifth\n/memory summary\n/quit\n",
                                  ("--memory-summary", "--memory-turns", "4"))
            assert result.returncode == 0 and "Compact summary: fixture-label-cobalt" in result.stdout, result
            assert len(PROMPTS) == before + 6 and "Compact summary: fixture-label-cobalt" in PROMPTS[-1]
            # Private UUID directory, offline authenticated listing, and restore isolation.
            directory = Path(temp) / "conversations"
            named_options = [CLIENT, "--host", "127.0.0.1", "--port", str(encrypted),
                             "--encrypt", "--key", KEY, "--memory-dir", str(directory),
                             "--no-color", "--timeout", "5"]
            def named_client(lines, extra=(), environment=FILE_ENV):
                return subprocess.run(named_options + list(extra), input=lines, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, universal_newlines=True, env=environment, timeout=30)
            first = named_client("first-conversation-marker\n/memory uuid\n/memory save\n/quit\n",
                                 ("--conversation-name", "Fixture Alpha"))
            assert first.returncode == 0, first.stderr
            first_id = re.search(r"Conversation UUID: ([0-9a-f-]+)", first.stdout).group(1)
            second = named_client("second-conversation-marker\n/memory uuid\n/quit\n",
                                  ("--conversation-name", "Fixture Beta"))
            assert second.returncode == 0, second.stderr
            second_id = re.search(r"Conversation UUID: ([0-9a-f-]+)", second.stdout).group(1)
            assert first_id != second_id and uuid.UUID(first_id).version == 4
            first_file = directory / (first_id + ".aidmem")
            assert (directory.stat().st_mode & 0o777) == 0o700
            assert (first_file.stat().st_mode & 0o777) == 0o600
            assert b"Fixture Alpha" not in first_file.read_bytes()
            listing = subprocess.run([CLIENT, "--memory-dir", str(directory), "--memory-list"],
                                     env=FILE_ENV, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     universal_newlines=True, timeout=30)
            assert listing.returncode == 0 and first_id + " | Fixture Alpha" in listing.stdout
            assert second_id + " | Fixture Beta" in listing.stdout
            # Interactive storage authentication does not echo the key.
            # Offline listing must not require an AID transport key or provider.
            master, slave = pty.openpty()
            interactive = subprocess.Popen([CLIENT, "--memory-dir", str(directory), "--memory-list", "--no-color"],
                                           stdin=slave, stdout=slave, stderr=slave, env=ENV)
            os.close(slave)
            transcript = bytearray()
            try:
                deadline = time.monotonic() + 10
                while b"Memory passphrase:" not in transcript and time.monotonic() < deadline:
                    if select.select([master], [], [], 0.2)[0]:
                        transcript.extend(os.read(master, 4096))
                assert b"Memory passphrase:" in transcript
                os.write(master, FILE_ENV["AID_MEMORY_KEY"].encode() + b"\n")
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline:
                    if select.select([master], [], [], 0.2)[0]:
                        try:
                            data = os.read(master, 4096)
                        except OSError:
                            break
                        if not data:
                            break
                        transcript.extend(data)
                    elif interactive.poll() is not None:
                        break
                assert interactive.wait(timeout=5) == 0
                assert b"Fixture Alpha" in transcript and b"Fixture Beta" in transcript
                assert FILE_ENV["AID_MEMORY_KEY"].encode() not in transcript
            finally:
                os.close(master)
                if interactive.poll() is None:
                    interactive.kill()
                    interactive.wait()
            result = named_client("recall my marker\n/memory name Fixture Renamed\n/memory save\n"
                                  "/memory name Temporary title\n/memory restore\n/memory uuid\n/quit\n",
                                  ("--conversation", first_id))
            assert result.returncode == 0, result.stderr
            assert "first-conversation-marker" in PROMPTS[-1] and "second-conversation-marker" not in PROMPTS[-1]
            assert "Title: Fixture Renamed" in result.stdout and first_id in result.stdout
            # Live restore from the same command line shown by /memory list.
            # No new blank conversation file on the initial switch.
            before_files = set(directory.glob("*.aidmem"))
            before = len(PROMPTS)
            result = named_client("/help\n/memory --help\n/memory load --help\n"
                                  "/memory list\n/memory load " + first_id +
                                  "\n/memory status\n/session memory\nrecall-first-live\n"
                                  "/memory restore Fixture Beta\n/memory uuid\nrecall-second-live\n"
                                  "/memory restore " + first_id + "\nrecall-first-again\n/quit\n")
            assert result.returncode == 0, result.stderr
            assert result.stdout.count("/memory restore UUID") >= 3, result.stdout
            assert "/memory save " in result.stdout and "/memory load [UUID|TITLE]" in result.stdout
            assert result.stdout.count("Memory loaded.") == 3, result.stdout
            assert "Turns: 0/6" in result.stdout
            assert "Title: Fixture Renamed" in result.stdout and "Title: Fixture Beta" in result.stdout
            assert set(directory.glob("*.aidmem")) == before_files
            assert len(PROMPTS) == before + 3
            assert "first-conversation-marker" in PROMPTS[-3] and "second-conversation-marker" not in PROMPTS[-3]
            assert "second-conversation-marker" in PROMPTS[-2] and "first-conversation-marker" not in PROMPTS[-2]
            assert "recall-first-live" in PROMPTS[-1] and "recall-second-live" not in PROMPTS[-1]

            # New meaningful work is saved automatically before switching;
            # summaries, facts, transcript and identity stay separate.
            result = named_client("/memory name Work before switch\n/memory remember outgoing-unique-fact\n"
                                  "outgoing-unique-turn\nfixture-label-cobalt\n/memory summarize\n/memory restore " + first_id +
                                  "\n/memory facts\nrecall-after-outgoing\n/quit\n")
            assert result.returncode == 0 and "Memory loaded." in result.stdout, result
            outgoing_id = re.search(r"Conversation UUID: ([0-9a-f-]+)", result.stdout).group(1)
            assert outgoing_id not in (first_id, second_id)
            assert "outgoing-unique-fact" not in PROMPTS[-1] and "outgoing-unique-turn" not in PROMPTS[-1]
            result = named_client("/memory restore Work before switch\n/memory facts\nrecall-outgoing\n/quit\n")
            assert result.returncode == 0 and "Fact 1: outgoing-unique-fact" in result.stdout
            assert "Compact summary: earlier chat" in PROMPTS[-1] and "first-conversation-marker" not in PROMPTS[-1]
            assert "fixture-label-cobalt" in PROMPTS[-1]

            # Failure cases leave current data, UUID, title and lock untouched.
            duplicate = named_client("/quit\n", ("--conversation-name", "Fixture Beta"))
            assert duplicate.returncode == 0, duplicate.stderr
            missing_id = str(uuid.uuid4())
            corrupt_id = str(uuid.uuid4())
            corrupt = directory / (corrupt_id + ".aidmem")
            corrupt.write_bytes(b"invalid encrypted file")
            corrupt.chmod(0o600)
            second_file = directory / (second_id + ".aidmem")
            second_bytes = second_file.read_bytes()
            with open(str(second_file) + ".lock", "r+b") as lock:
                fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                result = named_client("/memory restore " + second_id +
                                      "\n/memory restore Fixture Beta\n/memory restore " + missing_id +
                                      "\n/memory restore " + corrupt_id +
                                      "\n/memory restore ../escape\n/memory uuid\n/memory facts\n"
                                      "recall-after-rejection\n/quit\n",
                                      ("--conversation", outgoing_id))
            assert result.returncode == 0, result.stderr
            for expected in ("Cannot lock target", "ambiguous", "not found", "Memory load failed",
                             "No authenticated saved conversation"):
                assert expected in result.stderr, (expected, result.stderr)
            assert "Memory loaded." not in result.stdout
            assert "Title: Work before switch" in result.stdout
            assert "Fact 1: outgoing-unique-fact" in result.stdout and "fixture-label-cobalt" in PROMPTS[-1]
            assert not (directory / (missing_id + ".aidmem")).exists()
            assert second_file.read_bytes() == second_bytes
            assert corrupt.read_bytes() == b"invalid encrypted file"
            # Same UUID must reload the existing lock and discard an unsaved rename.
            result = named_client("/memory name unsaved-title\n/memory load " + outgoing_id +
                                  "\n/memory uuid\n/quit\n", ("--conversation", outgoing_id))
            assert result.returncode == 0 and "Memory loaded." in result.stdout
            assert result.stdout.count("Title: Work before switch") >= 2
            print("Live restore: help, UUID/title aliases, autosave, isolation, duplicate/missing/corrupt/locked targets: PASS")
            for invalid in ("../escape", str(uuid.uuid4())):
                assert named_client("/quit\n", ("--conversation", invalid)).returncode != 0
            swapped_id = str(uuid.uuid4())
            swapped = directory / (swapped_id + ".aidmem")
            swapped.write_bytes(first_file.read_bytes())
            swapped.chmod(0o600)
            assert named_client("/quit\n", ("--conversation", swapped_id)).returncode != 0
            directory.chmod(0o755)
            rejected = named_client("/quit\n", ("--conversation", first_id))
            assert rejected.returncode != 0 and "permissions are 0755" in rejected.stderr
            assert (directory.stat().st_mode & 0o777) == 0o755
            directory.chmod(0o700)
            def list_directory(path):
                return subprocess.run([CLIENT, "--memory-dir", str(path), "--memory-list", "--no-color"],
                                      env=FILE_ENV, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                      universal_newlines=True, timeout=30)
            ordinary = Path(temp) / "ordinary"
            ordinary.mkdir(mode=0o755)
            ordinary.chmod(0o755)
            result = list_directory(ordinary)
            assert result.returncode != 0 and "chmod 700" in result.stderr
            ordinary.chmod(0o700)
            assert list_directory(ordinary).returncode == 0
            child = ordinary / "private-child"
            assert list_directory(child).returncode == 0
            assert (child.stat().st_mode & 0o777) == 0o700
            missing = ordinary / "missing-parent" / "child"
            result = list_directory(missing)
            assert result.returncode != 0 and "parent directory does not exist" in result.stderr
            missing.parent.mkdir()
            assert list_directory(missing).returncode == 0
            alias = Path(temp) / "directory-alias"
            alias.symlink_to(child)
            for path in (str(alias), str(alias) + "/"):
                result = list_directory(path)
                assert result.returncode != 0 and "symbolic link" in result.stderr
            print("Memory directory: mode diagnostics, private subdirectories, missing parents and symlink rejection: PASS")
            print("Encrypted conversations: AES-GCM, UUID, titles, wrong key, tampering, locks, migration and isolation: PASS")
            print("Memory summaries: default off, runtime policy, compact/clear, isolated sessions, failures and private turns: PASS")
            print("Client summaries and facts: manual/auto, encrypted persistence, search, forget, corrupt input, clear: PASS")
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
