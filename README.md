# AID 0.5.1-web-search-dev5 — web search and secure optional client downloads

The 0.5.0 LDAP/native-tools milestone is the stable base. The optional
[maps module](plugins/maps/README.md) provides driving, walking and cycling
route estimates, available as /maps and automatic AI tool calls. See the
plugin README for the dedicated free HeiGIT API key and setup. The optional
[calculator module](plugins/calculator/README.md) adds offline scientific
expressions and unit conversions through /calc and /convert, or automatic
AI tool calls. No additional API key is needed. The optional
[recipes module](plugins/recipes/README.md) searches a local, editable recipe
library, scales ingredient quantities, and converts US cooking units to metric.
Use /recipes or /recipe; the included starter library works without setup.
Optional online discovery via /recipes online or /recipeweb searches
Wikibooks Cookbook and TheMealDB using their APIs. See the plugin README
for opt-in environment settings and development key requirements. Online
results are numbered; use /recipes show <number> to view details and
/recipes bookmark <number> in privileged mode to save a persistent UUID
when shared bookmark storage is configured. The optional [DNS module](plugins/dns/README.md)
adds read-only A, AAAA, PTR, MX, NS, CNAME, TXT, SOA, SRV and CAA records
using /dns or automatic AI tools and the daemon host's configured resolver.
It requires no API key or extra runtime library; use trusted clients and
consider internal DNS disclosure before enabling automatic tools.
The optional [web search module](plugins/web/README.md) adds public web
and business search with source links using an administrator-selected
SearXNG instance. /web and /business work manually and as automatic AI
tools; results are numbered and scoped to the current session. Dev2 adds
opt-in public HTTPS page reading with /web open N [part] and the webopen
AI tool, with verified TLS and bounded extraction. Dev3 adds opt-in, privileged, manually confirmed
server file downloads with bounded disk streaming and SHA-256 receipts.
AI may propose but cannot execute downloads. Dev4 adds opt-in, manually
confirmed TCP/TLS delivery to text client 0.1.10 on the same numeric port
as encrypted UDP. Dev5 leaves the daemon running if the optional TCP/TLS
configuration fails; /status reports actual file delivery availability.
A verified business directory provider remains planned.
See its README for configuration, private service setup and limits.

Client library development: [libaidclient 0.1.1](clients/libaidclient/README.md)
provides UDP, UNIX and serial transport for text client 0.1.12. The daemon is unchanged.
Use `make libaidclient`, `make test-libaidclient` and
`make test-serial-client` from the repository root.
The optional [LDAP administration module](plugins/ldap/README.md) adds
privileged directory search, record viewing, tree, RootDSE and schema discovery.
Local UNIX is supported by default; ALLOW_ENCRYPTED_UDP=Yes in the private
plugin config explicitly permits read-only access on an encrypted UDP listener.
Plaintext UDP and serial are always rejected. AID1 is legacy encryption without
message authentication or replay protection; use an independently protected
network. USE_SYSTEM_LDAP=Yes inherits the existing lookup settings;
No selects an independent verified-TLS directory. ALLOW_AI_READ=Yes explicitly
permits automatic read-only LDAP tools for authorized AID# sessions when
ai_tools_enabled=true; default No keeps directory access manual-only.
Directory results may be sent to the configured AI provider. Restricted-tool
turns are not retained in daemon chat history. The separate manual
/ldap_write supports default-off confirmed record add, metadata replacement,
same-parent rename and single-entry delete within a delegated subtree.
Separately gated additive custom schema attributes and auxiliary classes
use independent credentials and an owned OID/name prefix. All writes are
local UNIX only; AI, UDP and serial writes remain unavailable.


See [README-LDAP.md](README-LDAP.md) for the optional LDAP authentication
worker, setup, prompt-aware local test console and validation instructions.

## Native text client

The standalone C [AID text client](clients/aid-text-client/README.md) is
maintained here in `clients/aid-text-client/` with its own version, source,
Makefile and tests. Its build is independent of the daemon and uses OpenSSL
without GTK or GLib. Build from the full repository (shared C memory modules
are in `common/`). Version 0.1.9 supports optional extended conversation memory,
configurable terminal colors,
prompt-aware LDAP and local-password authentication, AID1 UDP and local UNIX
sockets. Interactive /help appends the local client command reference,
including /color and /colors, to the daemon response.

From the repository root:

    make -C clients/aid-text-client
    make -C clients/aid-text-client PYTHON=python3.11 test
    make -C clients/aid-text-client PREFIX=/usr install

For LDAP administration via SSH on the daemon host:

    aid-text-client --socket /run/aid/aid.sock

See the client README for color configuration and the explicit legacy AID1
credential-transport opt-in. The daemon's default build/install is unchanged.

# Plugin development checkpoint

See [README-PLUGINS.md](README-PLUGINS.md) for the current
plugin ABI, setup, tests and release status. The original documentation
below describes the inherited daemon features.

The optional [weather module](plugins/weather/README.md) provides current
conditions and a forecast through /weather without using the AI provider.
When ai_tools_enabled=true, Gemini and tool-capable OpenAI-compatible Chat
Completions models can invoke the weather plugin automatically from a normal
conversation. See the plugin README for setup.

# AID 0.4.6

**AID = AI Daemon**

AID is a small, headless AI gateway designed to let many different clients use one AI service without knowing anything about the provider behind it.

AID has **no MySQL/MariaDB dependency and never will**. Client applications are free to use databases on their own side if they need persistent history, indexing, telemetry, or other storage.

## Overview

AID 0.4.6 builds on the 0.4.5 multi-listener release, adding privileged runtime listener creation, stop, and reset commands with bounded AI-provider concurrency.

The 0.4.2 and 0.4.3 versioning, provider, security, and Cisco-style command work is preserved.

AID uses independent client sessions and allows several named UDP, UNIX-socket, and serial listeners to run in one daemon process.

Each active session owns:

- its own session ID
- its own session thread and bounded request queue
- its own conversation history
- its own auto-chunk state
- its own transport and listener identity
- its own request numbering

A slow AI request in one session does not block request intake or other sessions with available AI-worker capacity. Up to `max_ai_workers` provider calls run at once; additional requests wait in their session queues.

Example:

```text
                 AID AI Gateway
                       |
                I/O / Dispatcher
                       |
       +---------------+---------------+
       |               |               |
   session 1       session 2       session 3
    worker           worker           worker
       |               |               |
      GTK             TUI            KiCad
       |               |               |
      AI #1           AI #2          AI #3
```

If the KiCad request takes 15 seconds, the TUI and GTK sessions can continue independently as long as provider slots are available. If all eight slots are occupied, additional requests wait in their own session queues.

## Multi-listener transports

AID 0.4.6 can run multiple named listeners concurrently in one process. The configured listener list may contain up to `max_listeners` entries, with a compiled safety ceiling of 32. Each endpoint has its own identity, endpoint settings, enabled state, and encryption policy. One listener failing to bind is logged and does not prevent other listeners from starting; AID exits if none can start.

Supported listener types are:

- UDP
- UNIX domain socket
- Serial/COM-style device

The transport layer does not know which AI provider is being used. All transports feed the same session manager and provider configuration.

### Named listener configuration

Put global settings first, then define one section per endpoint. Section names must be unique, lowercase, at most 64 characters, and use only letters, digits, and hyphens.

```ini
[listener:udp-clients]
type=udp
enabled=true
bind=0.0.0.0
port=5555
encryption=true

[listener:local-apps]
type=unix
enabled=true
path=/run/aid/aid.sock
encryption=false
terminator=\n
response_terminator=\n
[listener:serial-controller]
type=serial
enabled=false
device=/dev/ttyUSB0
baud=115200
data_bits=8
stop_bits=1
parity=none
encryption=false
terminator=\n
response_terminator=\n
```

Listener fields:

- UDP: `bind`, `port`
- UNIX socket: `path`
- Serial: `device`, `baud`, `data_bits`, `stop_bits`, `parity`
- All transports: `enabled`, `encryption`
- UNIX/serial streams: `terminator`, `response_terminator`

`encryption=` overrides the global `encryption_enabled` default for that listener. If encryption is enabled for any listener, configure a strong `master_key`. Existing `io_type`, `udp_port`, `unix_socket`, and `serial_*` global settings remain supported as the legacy single-listener configuration when no named listener sections are present. For named listeners, use `--listener-override NAME.FIELD=VALUE` or `AID_LISTENER_<NAME>_<FIELD>` environment variables to override a particular endpoint.

Read-only listener inspection is available from clients with `/listeners` or `/listener status`.

### Quick start: configuring multiple listeners

1. Copy the example configuration and edit it:

   ```sh
   cp config/aid.conf.example ./aid.conf
   ${EDITOR:-nano} ./aid.conf
   ```

2. Set your AI provider, model, provider API key, and a strong `master_key`. The example has two encrypted UDP listeners, one UNIX socket, and one disabled serial listener. Keep the UDP master key identical to the one configured in each encrypted client.

3. For each endpoint, add a uniquely named section. For example, another UDP port:

   ```ini
   [listener:udp-tools]
   type=udp
   enabled=true
   bind=0.0.0.0
   port=5557
   encryption=true
   ```

   For a local application, add a separate UNIX socket section with its own `path`. For a serial device, enable the sample `[listener:serial-controller]` section and set the correct device and baud rate. Do not configure two listeners to use the same UDP address/port or UNIX socket path.

4. Start AID in the foreground for the first test:

   ```sh
   ./aid --config ./aid.conf --foreground --verbose
   ```

5. From an AID client, run `/listeners` to see which endpoints came up. `UP` means the endpoint opened successfully; `DOWN` or a startup error means check the log, permissions, address/port conflicts, and device path. Once the configuration is correct, install it at `/etc/aid/aid.conf` or pass its path with `--config`.

To override a named listener without editing the file, use a listener override such as `--listener-override udp-tools.port=5558`, or set `AID_LISTENER_UDP_TOOLS_PORT=5558`. Environment overrides are applied after the config file and CLI options. Avoid placing secrets directly on the command line where they may be visible in process listings.

## Session model

AID treats a client connection as an independent conversation session.

### UDP

For UDP, the session is associated with the receiving listener plus the client's source address and source port. The same peer using two configured UDP listeners gets separate sessions.

```text
192.168.1.20:42001 -> session 1
192.168.1.21:42111 -> session 2
192.168.1.30:49800 -> session 3
```

Additional datagrams from the same source return to the same session and are queued behind any request already being processed for that session.

### UNIX socket

Each accepted UNIX socket connection gets its own session and session thread. Its response is routed through the listener that accepted it.

For large one-shot streams, configure an empty request terminator so EOF marks the end of the request:

```ini
terminator=
```

For the legacy single-listener configuration, use `serial_terminator=` instead.

Then a command such as:

```sh
journalctl -b | socat - UNIX-CONNECT:/run/aid/aid.sock
```

can be received as one logical request instead of one request per journal line.

### Serial

Each configured serial device has its own listener and its own session when traffic arrives. Serial requests use that listener's configured request terminator.

## Conversation memory

AID retains complete user/assistant turns in bounded per-session RAM. Before
appending a new successful turn, it evicts the oldest complete turns until
both limits can be met. A single oversized turn is skipped, not truncated.
Commands, failed provider requests and restricted LDAP-tool turns are not
retained. History stays separate from the current request's auto-chunking.

Defaults (global settings in aid.conf, before named listener sections):

```ini
session_history_enabled=true
session_history_max=131072
session_history_turns=32
```

One turn means one user request and its successful assistant response.
The byte limit includes allocated turn records and text buffers; it is not
a token limit or a limit on total process RSS. At the defaults, 32 full
session histories use at most 4 MiB of accounted history allocations,
plus allocator overhead, worker stacks, provider buffers and other daemon
resources. Limits: 1–4096 turns, 1024–16777216 bytes per session. The first
limit reached wins. Disable memory to discard existing daemon histories.

```text
/session memory
/session memory clear
/session memory set enabled true|false
/session memory set turns 32
/session memory set bytes 131072
```

The first two commands are available to ordinary clients and apply to their
own session. The three set commands require privileged EXEC; they change
global limits immediately, including trimming existing histories, but do
not rewrite aid.conf. Debug logging reports turn/byte/eviction counts, not
history contents. Idle UDP history is tied to the existing transport
session; a changed UDP source port can create a new session.

### Idle session retirement (memory-dev4)

The main I/O loop reclaims UDP sessions after a configurable period without
traffic or an outstanding AI/plugin/LDAP request. No extra cleanup thread
is needed. On expiration the worker is joined, its RAM history and summary
are released, and its privilege is reset. A returning endpoint starts a
new user-mode session; the text client's extended memory can provide
continuity. Saved encrypted conversations are not affected.

```ini
session_idle_timeout=1800
```

The default is 30 minutes; valid values are 0 (disabled) through 604800
seconds (7 days). Use `--session-idle-timeout N` or
`AID_SESSION_IDLE_TIMEOUT=N` for startup overrides. Configuration precedence
is unchanged. Runtime settings:

```text
/sessions timeout
/sessions timeout 900
/stats
```

Setting a new timeout requires privileged EXEC and is not written to the
configuration file. Shortening it can expire already-idle UDP sessions
immediately. `/stats` reports expired UDP sessions. A slow active request,
queued request or pending LDAP authentication is not interrupted. After
expiration, use `/session` to check the new session and `/enable` if needed.

UNIX sockets instead retire on EOF after completing pending responses; their
buffers are released on worker join. Serial sessions retain their existing
lifecycle. UDP clients that simply exit cannot signal network disconnect;
their slots remain until expiry. A full session table is still bounded and
does not evict active or not-yet-expired clients.

### Optional AI-powered rolling summaries

For longer conversations, enable the independent summary budget:

```ini
memory_summary_enabled=false
memory_summary_threshold=24
memory_summary_max=8192
```

Off by default: enabling this setting permits extra AI provider calls.
On an ordinary daemon-owned conversation, when there are at least two
complete turns and the configured threshold (or 75% of the raw history byte
limit) is reached, the current session worker attempts to summarize up to
half of the oldest complete turns into a compact working summary. It
includes the previous summary in the new summary request, limits input to
32 KiB, excludes privileged turns and uses no plugins, auto-chunking or
additional retries. It removes the selected old turns only after a valid
summary succeeds. A failed attempt leaves normal FIFO retention in effect
and waits for eight new retained turns before attempting again.

The summary has a separate hard storage cap (256–8192 bytes, default
8192; up to 256 KiB across 32 sessions). The raw history cap still applies.
The summary is supplied before the recent raw turns on ordinary requests,
not on privileged requests or requests with client-owned context. A very
large or privileged oldest turn can prevent compaction until FIFO eviction.
Summary text is model-generated and potentially incomplete; not durable
factual truth. It is not logged, and user secrets should never enter chat.

```text
/session memory
/session memory summary
/session memory clear
/session memory set summary-enabled true
/session memory set summary-threshold 24
/session memory set summary-bytes 8192
```

The set commands are privileged and session-wide configuration still
applies to all sessions. Clearing history clears its summary; disabling
summaries discards existing daemon summaries. CLI:
`--memory-summary-enabled BOOL`, `--memory-summary-threshold N`,
`--memory-summary-max BYTES`. Environment (highest precedence):
`AID_MEMORY_SUMMARY_ENABLED`, `AID_MEMORY_SUMMARY_THRESHOLD`,
`AID_MEMORY_SUMMARY_MAX`. Threshold range 2–4096.
Summarization and the ordinary reply are sequential calls within the
existing AI-worker slot: opt in only when extra latency/quota is acceptable.

### Extended client memory (optional)

The 0.1.9 text client can retain up to 500 complete turns or 4 MiB locally
and send up to 8192 bytes of selected context per ordinary chat request.
Selection uses recent turns and simple keyword matching against earlier
turns. Context may help the AI recall an older fact, but is not guaranteed
to include every fact. Use encrypted UDP or the trusted local UNIX socket.
The client negotiates support; older daemons retain normal chat behavior.
When enabled, the client's context replaces the daemon history for that
request (rather than recursively appending it). Ordinary keyword recall requires no extra AI call, database,
or plugin. Optional client summarization uses the same summary policy, a
separate versioned request and a 2048-byte summary limit; explicit facts
are kept separately and may be recalled without additional provider calls. Authentication and privileged chat are excluded
from client memory. Session privilege is never restored from memory.

```sh
aid-text-client --host aid.example.org --port 5556 --encrypt --memory
aid-text-client --socket /run/aid/aid.sock --memory-file "$HOME/aid-chat.memory"
```

The file is optional, owner-only and **AES-256-GCM encrypted at rest**,
with a separate passphrase requested by the client. UUID-named files,
encrypted titles, offline listing, and save/restore are available with
`--memory-dir`, `--conversation` and `--memory-list`. Interactive
`/memory restore UUID` or `/memory load TITLE` switches to another saved
conversation, saving outgoing work first. Bare restore reloads the current
file. See `/memory --help` for syntax. Legacy plaintext
files require an explicit `--memory-import-legacy` migration. No daemon
storage, provider calls or new library dependencies are needed. Do not
record secrets in ordinary chat. AID1 itself lacks authentication and replay protection;
use an independently protected network such as a VPN for remote access.
See the [client README](clients/aid-text-client/README.md#extended-conversation-memory)
for local commands, limits, persistence and restart behavior.

Run `make PYTHON=python3.11 test-memory` for the offline rolling-history,
protocol and real encrypted UDP integration tests. It also includes
`test-session-lifecycle`: UDP expiry and privilege reset, busy/queued request
protection, UNIX EOF/half-close, slot reuse and a 320-turn bounded-RSS soak
against a local mock provider. `test-session-reap` exercises 64 real worker
exits without a socket. No external AI API key or paid calls are required.
The RSS check is a regression guard, not proof of leak-free multi-week
operation.

## Concurrency

The maximum number of active sessions and simultaneous provider calls is configurable:

```ini
max_sessions=32
max_ai_workers=8
```

`max_sessions` accepts 1-32; `max_ai_workers` accepts 1 through the configured session limit. Each active session has one lightweight session thread and a bounded request queue. Provider calls are limited globally by `max_ai_workers` (default 8), so 32 sessions do not trigger 32 simultaneous AI calls.

Defaults:

```ini
max_sessions=32
max_ai_workers=8
max_queued_requests=8
max_listeners=32
```

Valid ranges: sessions 1-32, AI workers 1 through the session limit, queued requests 1-1024 per session, and configured listeners 1-32. Queue overflow receives a controlled error.

The worker performs the potentially slow operation:

```text
request
   |
   v
session queue
   |
   v
worker thread
   |
   v
auto-chunk
   |
   v
AI provider / libcurl
   |
   v
response
```

The main I/O loop remains available to accept other clients while workers are waiting for remote AI services.

The AI-worker limit is a concurrency gate around provider calls, while session threads preserve sequential processing and independent histories. No session mutex is held during the provider network call.

## Architecture

```text
DaemonContext
|
+-- runtime
+-- files
+-- provider
+-- security
+-- retry
+-- chunk
+-- io defaults (legacy single-listener mode)
+-- listeners[0..31]
+-- AI concurrency gate (default 8 provider calls)
+-- stats
+-- error
|
+-- sessions[0..31]
     |
     +-- session ID
     +-- pthread
     +-- transport
     +-- request queue
     +-- conversation
     +-- chunk state
```

The main data flow is:

```text
I/O event
   -> identify/create session
   -> enqueue request
   -> session worker
   -> provider
   -> send response to same session
```

The I/O layer does not contain provider-specific logic.

The provider layer does not contain transport-specific logic.

## No MySQL / MariaDB

AID does not link against MySQL or MariaDB.

That is intentional and permanent for the daemon architecture.

A client can use whatever storage it wants:

```text
KiCad plugin -> AID -> Gemini
     |
     +-> optional client-side database
```

or:

```text
GTK client -> AID -> OpenAI-compatible provider
     |
     +-> optional client-side history/database
```

AID itself keeps only bounded in-memory session history.

## Providers

The existing provider abstraction remains:

- Gemini
- OpenAI-compatible APIs
- other compatible providers can be added without changing the I/O layer

Gemini uses the standard `generateContent` endpoint in the current provider implementation.

## Auto-chunk

Large requests are automatically split according to:

```ini
auto_chunk_enabled=true
auto_chunk_max=32768
auto_chunk_overlap=1024
```

Chunk processing belongs to the session worker, so two simultaneous sessions do not share mutable chunk counters.

When multiple chunks are required, AID analyzes the chunks and performs a final synthesis request before returning the response to the client.

## Retry

```ini
ai_retry_enabled=true
ai_retry_max_retries=3
ai_retry_delay_sec=2
```

Retry state used by a provider call is local to the session worker. Aggregate retry statistics remain in the daemon statistics structure.

Retry count is 0–100 **additional** attempts (one initial attempt even if
retry is off). Base delay is 0–3600 seconds. These bounds apply equally to
the configuration file, `--retries` / `--retry-delay`, `AID_RETRIES` /
`AID_RETRY_DELAY` and privileged EXEC commands. Malformed or out-of-range
startup values fail with a setting-specific diagnostic; malformed EXEC
values leave the previous setting unchanged. Each supplied startup value
must be valid, even if a later source overrides it.

Each individual sleep is capped at 60 seconds. Finite nonnegative numeric
provider retry_after values are honored within this bound; invalid hints
fall back to the bounded exponential delay. Fractional seconds are still
rounded down to whole seconds. The worker copies settings under the same
mutex used by runtime updates; existing in-flight work retains its snapshot.

Run `make PYTHON=python3.11 test-retry` for arithmetic and configuration/EXEC
regressions. For a GCC/Clang sanitizer run:
```sh
make RETRY_TEST_SANITIZERS="-fsanitize=undefined,float-cast-overflow -fno-sanitize-recover=all" test-retry-unit
```


## Encrypted I/O

When enabled:

```ini
encryption_enabled=true
master_key=your-secret
```

Each listener independently determines whether inbound and outbound client payloads use the existing AID1 encrypted transport. The global `encryption_enabled` setting is the default for listeners without an explicit `encryption=` value; a named listener can override it.

The inherited 0.2 transport format remains based on the existing `crypto.c` AES-256-CBC/PBKDF2 implementation. The AID1 wire framing and key derivation remain unchanged in 0.4.6, and the regression suite checks encrypted UDP request/response interoperability.

Important: AES-CBC provides confidentiality but does not provide authenticated encryption or replay protection. A future protocol revision should add authenticated framing before encrypted AID is treated as hostile-network-grade transport security.

## Configuration precedence

Highest priority is:

```text
ENVIRONMENT
     ^
     |
COMMAND LINE
     ^
     |
CONFIG FILE
```

So:

```text
config < command line < environment
```

Global settings have `AID_*` environment equivalents. Named listeners can be overridden with `--listener-override NAME.FIELD=VALUE` or per-listener environment variables such as `AID_LISTENER_UDP_CLIENTS_PORT=5557`. Listener names are normalized to uppercase, with punctuation converted to underscores.

## Command-line options

```text
-c, --config FILE
-f, --foreground
-v, --verbose
-d, --debug
    --no-debug
    --dump-config

    --io unix|serial|udp
    --max-sessions N
    --max-ai-workers N
    --max-queued-requests N
    --max-listeners N
    --listener-override NAME.FIELD=VALUE
    --session-history BYTES
    --session-history-turns N
    --session-history-enabled true|false
    --memory-summary-enabled BOOL
    --memory-summary-threshold N
    --memory-summary-max BYTES

    --unix-socket PATH
    --udp-bind ADDRESS
    --udp-port PORT
    --serial-device DEVICE
    --serial-baud BAUD
    --serial-data-bits N
    --serial-stop-bits N
    --serial-parity none|even|odd
    --serial-terminator STRING
    --response-terminator STRING

    --provider NAME
    --model NAME
    --base-url URL
    --endpoint PATH

    --encrypt
    --no-encrypt
    --master-key KEY

    --max-chunk BYTES
    --chunk-overlap BYTES
    --retries N
    --retry-delay SEC

-V, --version
-h, --help
```

## Environment variables

Examples:

```sh
AID_MAX_SESSIONS=16
AID_MAX_AI_WORKERS=8
AID_MAX_QUEUED_REQUESTS=8
AID_MAX_LISTENERS=32
AID_SESSION_HISTORY=262144
AID_SESSION_HISTORY_TURNS=64
AID_SESSION_HISTORY_ENABLED=true
AID_MEMORY_SUMMARY_ENABLED=false
AID_MEMORY_SUMMARY_THRESHOLD=24
AID_MEMORY_SUMMARY_MAX=8192
AID_LISTENER_UDP_CLIENTS_PORT=5557
AID_PROVIDER=gemini
AID_MODEL=gemini-2.5-flash
AID_VERBOSE=1
AID_DEBUG=1
```

Boolean values accept:

```text
1 / 0
true / false
yes / no
on / off
```

## Build dependencies

AID is intentionally small. It requires:

- POSIX C compiler
- pthreads
- libcurl
- json-c
- OpenSSL
- pkg-config
- Python 3 (only for the automated integration tests)

It does **not** require:

- GTK
- GLib
- VTE
- MariaDB/MySQL

The project retains the small `gboolean` compatibility layer used by 0.2, so GLib is not required merely for boolean types.

## Build

```sh
make
```

Both LDAP authentication and native plugin support are compiled in by
default (`WITH_LDAP=1 WITH_PLUGINS=1`). For an embedded/minimal build:

```sh
make WITH_LDAP=0 WITH_PLUGINS=0
```

Either option can be disabled independently. Changing these options, PREFIX
or PLUGIN_DIR automatically rebuilds the affected binaries. Use the same
options for build, test and install; runtime features still need to be
enabled in aid.conf. Run `make build-options` to see the selected options.

Run the automated tests:

```sh
make test
```

The suite covers crypto round trips, encrypted UDP compatibility, multiple simultaneous UDP listeners, UNIX sockets, serial PTY I/O, per-session privilege isolation, command help/status, configuration precedence, partial listener startup, bounded queues, and the eight-call provider concurrency limit using a local mock provider. It does not contact a real AI service.

Clean:

```sh
make clean
```

## First-time setup

Copy the sample configuration and edit it before starting the daemon:

```sh
sudo install -d -m 0750 /etc/aid
sudo cp config/aid.conf.example /etc/aid/aid.conf
sudoedit /etc/aid/aid.conf
```

At minimum, set the provider/model, supply the provider `api_key` (or `api_key_encrypted`), and replace `master_key=CHANGE-ME` with a strong shared secret. The example enables encryption on its UDP listeners, so the same master key must be configured in those clients. The sample serial listener is disabled until you set its device.

To encrypt an API key for the configuration file:

```sh
./aid-keygen 'YOUR_MASTER_KEY' 'YOUR_API_KEY'
```

Copy the resulting hex string to `api_key_encrypted=` and leave `api_key=` empty. For privileged CLI commands, generate the enable-password hash with `./aid-keygen --enable-password 'YOUR_PASSWORD'` and place the output in `enable_password_hash=`.

## Run

Foreground with the named listener configuration:

```sh
./aid --config /etc/aid/aid.conf --foreground
```

Verbose:

```sh
./aid --config /etc/aid/aid.conf --foreground --verbose
```

Debug:

```sh
./aid --config /etc/aid/aid.conf --foreground --debug
```

Show effective configuration:

```sh
./aid --dump-config
```

## Testing UDP

For a **plaintext** UDP listener configured with `encryption=false`, a quick status check is:

```sh
echo '/status' | nc -u -w1 127.0.0.1 5555
```

For a listener configured with `encryption=true`, use the AID text client with the same master key. Do not send plaintext commands to an encrypted listener.

Remember that UDP preserves datagram boundaries. A large stream such as `journalctl -b` will be received as multiple datagrams if the sender emits multiple datagrams.

For a large stream where one logical request is desired, use a UNIX stream connection with an empty request terminator and EOF as the boundary.

## Future client ecosystem

The intended AID ecosystem is deliberately client-agnostic:

```text
GTK client -----------+
TUI client ------------+
Windows client --------+--> AID --> AI provider
KiCad plugin ----------+
CLI client ------------+
industrial client -----+
```

Those clients may maintain their own UI state, databases, files, caches, or specialized context. AID only needs to provide the AI gateway service.

## Variable naming

AID 0.4 continues the cleanup toward descriptive variable names. Long-lived or semantically important values should prefer names such as:

```c
request_payload
response_data
session_index
client_fd
provider_response
request_length
conversation_length
```

Short loop counters are acceptable where their scope is obvious, but infrastructure state should be named for what it represents.

## Version history

### 0.4.5

- Moved interactive `/help` output into dedicated `help.c`/`help.h` module.
- Expanded the command reference with descriptions, privilege modes, listener commands, and `on`/`off`/`status` usage.
- Added a practical multi-listener configuration quick-start.

### 0.4.4

- multiple named UDP, UNIX-socket, and serial listeners in one daemon process
- per-listener endpoint settings and encryption policy
- listener-aware UDP session identity and response routing
- configurable listener, session, queue, and AI-call concurrency limits
- default of eight concurrent provider calls across up to 32 sessions
- bounded per-session request queues with controlled queue-full responses
- mode-aware Cisco-style help, listener status commands, and consistent boolean status reporting
- clean shutdown without joining session threads twice
- configuration sections, CLI listener overrides, and per-listener environment overrides
- partial listener startup: healthy listeners remain available if another endpoint fails
- safer UNIX socket path handling and 0660 socket permissions
- preserved AID1 encrypted transport compatibility

### 0.4.3

- asynchronous multi-client architecture
- one worker thread per active session
- bounded session table
- independent per-session request queues
- independent per-session conversation history
- session-local auto-chunk state
- session-local retry state
- UDP sessions identified by source address/port
- UNIX connections become independent sessions
- serial transport supported as a session
- large UNIX stream support with EOF request boundary when terminator is empty
- thread-safe aggregate statistics
- expanded descriptive variable naming in new/refactored code
- MySQL/MariaDB remains completely absent

### 0.3

- multi-session transport concept
- configurable session count
- groundwork for independent client state

### 0.2

- encrypted transport
- command-line switches
- environment overrides
- verbose/debug logging
- effective configuration dump

### 0.1

- original AID daemon foundation
- UDP/UNIX/serial I/O
- Gemini/OpenAI-compatible provider support
- auto-chunking
- retry handling
- credential encryption


## Privileged client commands

AID 0.4.3 and later add a small Cisco-style privilege model to the client command protocol. Every session starts in user mode with an `AID>` prompt. A session that successfully authenticates with `/enable <password>` enters privileged mode and is shown as `AID#`. Privilege is per session and never changes another client's privilege level.

Safe commands include `/help`, `/version`, `/status`, `/stats`, `/sessions`, `/session`, `/debug status`, `/verbose status`, and `/ai retry status`.

Privileged changes include `/debug on|off`, `/verbose on|off`, `/ai retry on|off`, `/ai retry max <n>`, `/ai retry delay <seconds>`, and `/dump config`. `/disable` returns the current session to user mode.

Configure the enable password with a PBKDF2-SHA256 hash:

```text
./aid-keygen --enable-password YOUR_PASSWORD
```

Place the resulting value in `enable_password_hash=` in `aid.conf`, or provide it through `AID_ENABLE_PASSWORD_HASH`. Use encrypted AID transport when transmitting `/enable <password>` so the password is not exposed on the network.

## Runtime listener management (0.4.6)

Listener management commands are available in privileged EXEC mode after `/enable <password>`. They apply to the running daemon only and are not written back to `aid.conf`.

```text
/listeners
/listeners add udp <name> <port> [bind-address]
/listeners add unix <name> <socket-path>
/listeners add serial <name> <device> [baud]
/listeners stop <name>
/listeners reset <name>
```

Examples:

```text
AID# /listeners add udp udp-tools 5556 0.0.0.0
AID# /listeners add unix local-apps /run/aid/local-apps.sock
AID# /listeners add serial serial-controller /dev/ttyUSB0 115200
AID# /listeners stop udp-tools
AID# /listeners reset udp-tools
```

Listener names are stable identifiers and may contain letters, digits, hyphens, and underscores. Names must be unique. UDP ports must be in the range 1-65535. The optional UDP bind address defaults to `0.0.0.0`. The optional serial baud rate defaults to `115200`; the device must exist and be accessible to the AID process. UDP encryption inherits the global encryption setting, while newly added UNIX and serial listeners default to plaintext. Configure the global master key and encryption settings carefully before exposing a UDP listener.

Adding a listener opens it immediately. If opening fails, AID reports the failure and logs the reason. `/listeners reset <name>` closes and reopens that endpoint with its existing settings; `/listeners stop <name>` closes it and marks it disabled. These commands do not stop other listeners or terminate the daemon. Runtime additions and state changes are lost when AID restarts.

### Crypto diagnostics (`aid-crypt`)

`make` also builds `aid-crypt`, a standalone diagnostic executable using the same
crypto functions as the daemon. `make install` installs it in `$(PREFIX)/bin`.

* `aid-crypt --self-test` checks stored-key encryption/decryption and UDP
  transport encryption/decryption round trips with non-secret test values.
* `aid-crypt --verify-key -c /etc/aid/aid.conf` reads the encrypted API key
  from that configuration file and prompts for its master key on the controlling
  terminal with echo disabled. It reports only success and key length, never
  the decrypted secret. It does **not** test whether the provider accepts it.

Run the key verification only on a trusted terminal. The utility does not
change the daemon, its configuration, or its listener settings.
