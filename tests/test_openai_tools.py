#!/usr/bin/env python3
"""Chat Completions protocol regression through a real UDP daemon."""
import json
import threading
from http.server import BaseHTTPRequestHandler
from http_compat import ThreadingHTTPServer
from test_ai_tools import daemon, client, request, weather_count, MockWeather

ERRORS = []
BODIES = []
REQUESTED = threading.Event()
CONTINUE = threading.Event()


def call(name="weather", args=None, identifier="call-1", raw=None):
    if args is None:
        args = {"location": "26452"}
    return {"id": identifier, "type": "function",
            "function": {"name": name, "arguments": json.dumps(args) if raw is None else raw}}


def reply(text=None, calls=None, finish=None):
    message = {"role": "assistant", "content": text, "reasoning_content": "private reasoning"}
    if calls is not None:
        message["tool_calls"] = calls
    return {"choices": [{"message": message, "finish_reason":
                         finish or ("tool_calls" if calls else "stop")}]}


class MockOpenAI(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        try:
            assert self.path == "/v1/chat/completions", self.path
            assert self.headers["Authorization"] == "Bearer not-a-real-key"
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            BODIES.append(body)
            payload = json.dumps(self.handle_body(body)).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        except Exception as error:
            ERRORS.append(repr(error))
            self.send_error(500)

    def handle_body(self, body):
        assert body["model"] == "test"
        messages = body["messages"]
        assert messages[0]["role"] == "system"
        assert messages[1]["role"] == "user"
        prompt = messages[1]["content"].split("User request:\n")[-1]
        if prompt in ("no auto tools", "disabled next request"):
            assert "tools" not in body and "tool_choice" not in body
            return reply("ordinary response")
        declarations = body["tools"]
        assert len(declarations) == 1 and declarations[0]["type"] == "function"
        function = declarations[0]["function"]
        assert function["name"] == "weather"
        assert function["parameters"]["required"] == ["location"]
        assert function["parameters"]["additionalProperties"] is False

        if len(messages) == 2:
            assert body["tool_choice"] == "auto"
            if prompt == "ordinary chat":
                return reply("ordinary response")
            if prompt == "good weather":
                return reply("checking", [call()])
            if prompt == "parallel weather":
                return reply(calls=[call(), call(args={"location": "39,-80", "metric": True,
                                                      "days": 2}, identifier="call-2")])
            if prompt in ("chain final", "chain exceeds", "duplicate round"):
                return reply(calls=[call()])
            if prompt == "too many":
                return reply(calls=[call(identifier="call-%d" % index) for index in range(5)])
            if prompt == "duplicate batch":
                return reply(calls=[call(), call()])
            if prompt == "truncated call":
                return reply(calls=[call()], finish="length")
            if prompt == "malformed call":
                return reply(calls=[call(), {"type": "function"}])
            if prompt == "bad JSON":
                return reply(calls=[call(raw="{")])
            if prompt == "bad argument":
                return reply(calls=[call(args={"location": "26452", "days": 100})])
            if prompt == "unexpected argument":
                return reply(calls=[call(args={"location": "26452", "command": "/enable"})])
            if prompt in ("privileged-tool", "legacy-tool", "bad-schema-tool", "unknown-tool"):
                return reply(calls=[call(name=prompt, args={})])
            if prompt == "weather error":
                return reply(calls=[call(args={"location": "Rate limit"})])
            if prompt == "disabled while waiting":
                REQUESTED.set()
                assert CONTINUE.wait(5)
                return reply(calls=[call()])
            raise AssertionError(prompt)

        # Replay assistant turns and verify exact call-ID/result pairing.
        index = 2
        total = 0
        while index < len(messages):
            assistant = messages[index]
            assert assistant["role"] == "assistant"
            assert "reasoning_content" not in assistant
            calls = assistant["tool_calls"]
            assert assistant["content"] == ("checking" if prompt == "good weather" else None)
            replies = messages[index+1:index+1+len(calls)]
            assert len(replies) == len(calls)
            assert all(result["role"] == "tool" for result in replies)
            assert [result["tool_call_id"] for result in replies] == [item["id"] for item in calls]
            results = [json.loads(result["content"]) for result in replies]
            total += len(calls)
            index += 1 + len(calls)
        assert body["tool_choice"] == ("none" if total == 4 else "auto")
        if prompt == "good weather":
            assert "Temperature: 50 F" in results[0]["output"]
            return reply("The weather is 50 F")
        if prompt == "parallel weather":
            assert len(results) == 2
            assert "Temperature: 10 C" in results[1]["output"]
            return reply("Two forecasts")
        if prompt == "duplicate round":
            return reply(calls=[call()])
        if prompt in ("chain final", "chain exceeds"):
            assert "output" in results[0]
            if total == 4 and prompt == "chain final":
                return reply("Four calls complete")
            return reply(calls=[call(identifier="call-%d" % (total+1))])
        if prompt == "weather error":
            assert "HTTP 429" in results[0]["error"]
        elif prompt in ("bad JSON", "bad argument", "unexpected argument"):
            assert "Invalid AI tool arguments" in results[0]["error"]
        else:
            assert "unavailable or unauthorized" in results[0]["error"]
        return reply("Handled tool error")


def main():
    with ThreadingHTTPServer(("127.0.0.1", 0), MockOpenAI) as provider, \
         ThreadingHTTPServer(("127.0.0.1", 0), MockWeather) as weather:
        for server in (provider, weather):
            threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            with daemon(provider.server_port, weather.server_port, False, "GPT") as port, client(port) as user:
                request(user, "no auto tools", "ordinary response")
                before = len(BODIES)
                request(user, "/weather 26452", "Temperature: 50 F")
                assert len(BODIES) == before
            with daemon(provider.server_port, weather.server_port, True, "GPT") as port, \
                 client(port) as user, client(port) as admin:
                request(user, "/plugins", "enabled (OpenAI-compatible)")
                request(user, "ordinary chat", "ordinary response")
                before = weather_count()
                request(user, "good weather", "The weather is 50 F")
                assert weather_count() == before + 2
                before = weather_count()
                request(user, "parallel weather", "Two forecasts")
                assert weather_count() == before + 3
                for prompt, expected in (("chain final", "Four calls complete"),
                                         ("chain exceeds", "limit exceeded")):
                    before = weather_count()
                    request(user, prompt, expected)
                    assert weather_count() == before + 8
                before = weather_count()
                request(user, "duplicate round", "malformed call")
                assert weather_count() == before + 2
                before = weather_count()
                request(user, "too many", "limit exceeded")
                for prompt in ("duplicate batch", "truncated call", "malformed call"):
                    request(user, prompt, "malformed call")
                request(admin, "/enable test-password", "Privileged mode enabled")
                request(admin, "privileged-tool", "Handled tool error")
                for prompt in ("legacy-tool", "bad-schema-tool", "unknown-tool",
                               "bad JSON", "bad argument", "unexpected argument"):
                    request(user, prompt, "Handled tool error")
                assert weather_count() == before
                request(user, "weather error", "Handled tool error")
                before = weather_count()
                user.send(b"disabled while waiting")
                assert REQUESTED.wait(5)
                request(admin, "/plugins disable weather", "disabled")
                CONTINUE.set()
                assert b"Handled tool error" in user.recv(65535)
                assert weather_count() == before
                request(user, "disabled next request", "ordinary response")
                request(user, "/weather 26452", "disabled")
                request(admin, "/plugins enable weather", "enabled")
                request(user, "/weather 26452", "Temperature: 50 F")
            assert not ERRORS, ERRORS
            print("OpenAI-compatible tool declarations, IDs, parallel/sequential calls, duplicate rejection, limits, errors, privilege, disable race and manual fallback: PASS")
        finally:
            CONTINUE.set()
            provider.shutdown()
            weather.shutdown()


if __name__ == "__main__":
    main()
