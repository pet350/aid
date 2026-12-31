# AID native plugins (ABI 1)

The 0.5.0 LDAP milestone is the stable base; 0.5.1-web-search-dev1 continues the
optional plugin expansion. See [maps setup](plugins/maps/README.md) and
[calculator setup](plugins/calculator/README.md), and
[recipes setup](plugins/recipes/README.md), [DNS setup](plugins/dns/README.md),
[LDAP administration setup](plugins/ldap/README.md), and [web search setup](plugins/web/README.md).
Existing plugin ABI remains unchanged.

## DaemonContext ownership (dev3a)

The session registry owns its entries, allocation lock and sequence ID.
The listener registry owns its entries, count and recursive lifecycle lock.
The flow_control subsystem owns the active worker count, mutex and condition.
The runtime structure retains startup configuration and process state. Each
session retains its own mutex and condition, and the plugin registry retains
its own mutex. Logging uses the existing single process-wide lock; the unused
root log_mutex has been removed.

Manual and AI-initiated plugin callbacks still execute synchronously on the
current session's worker, sharing the same configured worker limit. They
execute without holding the flow-control, registry or listener locks.
This is an internal layout refactor only; existing plugins need no rebuild.

## Build and install

Linux, C11, pthreads, libcurl, json-c and OpenSSL development packages,
pkg-config, make, and a C compiler. Native plugins additionally use the
system dynamic loader (libdl); the ABI SDK has no external dependencies.

The existing AID config and AID1 framing remain compatible. Use a development
machine first; back up your config and working daemon binary.

For an installation whose systemd service runs /usr/sbin/aid:

```sh
make clean
make -j"$(nproc)" PREFIX=/usr
make PREFIX=/usr plugins
make PREFIX=/usr test
sudo make PREFIX=/usr install
sudo make PREFIX=/usr install-example-plugin
```

The default prefix is /usr/local; use the same PREFIX and PLUGIN_DIR for both
build and install. The example, weather, maps, calculator, recipes, DNS, LDAP and web .so files are NOT installed by ordinary make install. See
[weather plugin setup and commands](plugins/weather/README.md).
The install target installs the SDK header and creates the plugin directory.
The GitHub development branch retains the existing systemd service unit.
Back up a locally customized service before running make install (which
installs the packaged unit when present). You can also copy a compiled plugin into the
configured directory manually.

LDAP and native plugin loading are both compiled in by default. Each is
independently optional at build time:

```sh
make -j"$(nproc)" PREFIX=/usr
make -j"$(nproc)" PREFIX=/usr WITH_LDAP=0
make -j"$(nproc)" PREFIX=/usr WITH_PLUGINS=0
make -j"$(nproc)" PREFIX=/usr WITH_LDAP=0 WITH_PLUGINS=0
```

Use `make build-options` to print effective options for the invocation.
The Makefile tracks these two switches, PREFIX and PLUGIN_DIR, and rebuilds
the daemon and utilities when their values change; no manual clean is needed
when switching these options. Use the same options for build, test and install
(which can also rebuild the binaries). Clean when changing the compiler,
arbitrary compiler/linker flags, or architecture. With WITH_PLUGINS=0,
standalone optional plugin build and test targets remain available, but
the daemon cannot load them.

Compilation support does not activate LDAP or plugins at runtime. AID still
accepts existing config files without any plugin keys; disable LDAP/plugin
runtime settings in aid.conf if those subsystems were compiled out.

## Enable and test

In the global portion of /etc/aid/aid.conf (before named listener blocks):

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
```

Only enable loading from an administrator-controlled directory. A directory
and each .so must be owned by root or the daemon effective user and not
group- or world-writable. AID rejects symlinks to .so files. Configure trusted
parent directories as well. The example is intentionally opt-in.

For the /usr prefix used above:

```sh
ls -l /usr/lib/aid/plugins/
systemctl restart aid
journalctl -u aid -n 40 --no-pager
```

The startup log should include the plugin name, version, ABI and operation
count. AID ignores individual invalid modules with a warning. A missing or
untrusted configured directory causes startup to fail. When compiled with
WITH_PLUGINS=0, explicitly requesting plugin loading causes a startup error.
With plugins disabled in configuration (the default), AID never scans.

Config < CLI < environment precedence is supported via:

| Config | CLI | Environment |
| --- | --- | --- |
| plugins_enabled | --plugins / --no-plugins | AID_PLUGINS_ENABLED |
| plugin_directory | --plugin-directory PATH | AID_PLUGIN_DIRECTORY |
| ai_tools_enabled | — | AID_AI_TOOLS_ENABLED |

Use the same text client, port and key as before. Example plaintext session:

```sh
aid-text-client --host 127.0.0.1 --port 5555 --timeout 30 --no-encrypt
```

Try:

```text
AID> /plugins
Native plugins: enabled (ABI 1)
Loaded: 1/32
  example              0.1.0        ENABLED  active=0

AID> /echo Hello from an AID plugin!
Hello from an AID plugin!

AID> /help
AID> /plugins commands
AID> /plugins info example
AID> /plugin-test
% Insufficient privilege. Enter enable mode first.
```

After successful /enable authentication:

```text
AID# /plugin-test
Plugin ABI 1 OK; session=1
AID# /plugins disable example
AID# /echo test
% Plugin is disabled.
AID# /plugins enable example
AID# /echo back online
back online
```

Install or replace .so files while the service is stopped, then restart.
Do not overwrite the file of a loaded native module. Disabling is immediate
for subsequent dispatch; already-running callbacks may finish. The runtime
enabled state is not persisted. There is deliberately no remote arbitrary
library-path loader, live rescan or hot unload in this checkpoint.

## Architecture

```text
              DaemonContext
                   |
                plugins
                   |
        entries[AID_MAX_PLUGINS]  (32)
           |    descriptor + state
           |    enabled + active_calls
           |
           +--> operations[] (0..16)
                     |
                     +--> execute(state, AIDPluginIO *)
```

- Public ABI: include/aid_plugin.h
- Core state: AidPluginContext in daemon_context.h
- Registry, lifecycle, command lookup: src/plugin_manager.c / .h
- Startup and shutdown: main.c / daemon_context.c
- User commands and dynamic /help: commands.c / help.c
- Callback execution: session_manager.c, through the bounded session queue
  and existing max_ai_workers concurrency budget.
- Example: plugins/example/example.c

Each operation describes its name, slash command, description, optional
parameter schema, callback and flags. Modules can register zero operations.
An AIDPluginIO instance carries one call's session ID, privilege state,
arguments and caller-owned response buffer. Plugins do not access the
daemon's private structures or provider credentials through the SDK.

Dev7 adds an optional exported `aid_plugin_initialize_with_host` startup hook
that replaces the ordinary initialize callback when present. It receives a
size-tagged AIDPluginHost with a borrowed read-only system LDAP lookup
configuration (NULL when disabled/not compiled). Trusted opting-in modules
must copy required values during startup and never log credentials. Host
and descriptor layout are independent; ABI 1 descriptors/IO are unchanged.
The AID_PLUGIN_LOCAL_ONLY operation flag limits privileged operations to
UNIX sessions. Normally this is manual-only; dev9 adds the explicit
restricted AI read exception described below.
Older daemons reject the new flag rather than permitting the command.
Dev8 adds AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP, an alternative to LOCAL_ONLY
for privileged operations. UNIX is accepted; plaintext UDP and
serial are rejected. For UDP, the daemon checks the live listener encryption
state under its mutex, then releases the mutex before consulting the optional
exported aid_plugin_allow_encrypted_udp policy hook. Its exact SDK signature
is in include/aid_plugin.h; it must return exactly 1 to allow the operation.
A missing hook or any other return value denies access. The pure hook uses
immutable plugin configuration and input, without I/O or state mutation.
For restricted AI reads the catalog check passes NULL input; handle this
without dereferencing it.
This does not make AID1 authenticated encryption; the LDAP plugin restricts
this default-off exception to read commands. ABI 1 layouts remain unchanged.

Dev9 adds AID_PLUGIN_AI_RESTRICTED_READ, an AI-only operation flag requiring
AI_CALLABLE, AI_JSON_INPUT, PRIVILEGED and exactly one of the transport flags.
Export the pure aid_plugin_allow_ai_read hook (AIDPluginAIReadPolicy) to
explicitly allow each operation using immutable startup state; only return
1 to allow. Catalog and dispatch both check opt-in, enabled state, transport,
queued privilege and the current session authorization generation. Ordinary
privileged operations remain unavailable to models. Missing or denying
policy hooks fail closed; the SDK layouts are unchanged. Never use this flag
for writes or any operation that can change external state.

LDAP admin dev1 appends an optional `auth_generation` field to AIDPluginIO
while retaining ABI 1 and the entire original prefix. Check struct_size
before reading the field; use AID_PLUGIN_IO_V1_SIZE when only the original
fields are needed. The updated daemon rejects queued privileged manual
operations if the authorization generation has changed. Existing compiled
plugins keep working with the updated daemon. A plugin that requires the
new field must reject older callers lacking it; /ldap_write requires it to
bind approval tokens to an authorization epoch. This operation uses only
USER_CALLABLE | PRIVILEGED | LOCAL_ONLY; it is never an AI tool.

The registry mutex protects enable state and active-call counters.
The session mutex protects session state and authorization. No plugin callback
runs under either mutex or the listener mutex. No plugin callback runs on the
listener thread. Registered commands are not sent to Gemini or another
provider and manual plugin output is not added to chat history. Automatic tool
results are sent to the provider for the current turn only; the final reply
is retained according to the usual session history rules, except that entire
turns advertising restricted read tools are excluded from history. Their
final response is discarded if privilege has changed. This cannot recall
information already sent to a provider or displayed to a client.

## Writing a plugin

Use a shared library built for the daemon's CPU architecture and instantiate
a static, immutable AIDPluginDescriptor. Export the SDK entry function aid_plugin_get_descriptor and any documented
optional hooks the module implements; additional private symbols can be static.
A plugin may initialize private state and release it after the daemon's workers
join. See the SDK header for ownership and thread-safety details.

For a standalone module:

```sh
cc -O2 -Wall -Wextra -std=c11 -fPIC -shared \
   -I/usr/include -o myplugin.so myplugin.c
```

Use standard system library linkage as needed. Linux file descriptor loading
uses /proc/self/fd; plugins relying on relative $ORIGIN dependency lookup
are not supported/tested in this checkpoint.

Maximum arguments: 16 KiB text. Maximum response: 8 KiB text. No binary
payloads or embedded NULs. Plugins must return the exact output_length, not
including NUL. Use a nonzero result for failure. The callback must not retain
any AIDPluginIO pointers beyond the call, must not alter read-only fields,
must not write past the caller-owned buffer, and must use finite network
timeouts. Thread-safe plugin code is required, since sessions can overlap.

Commands must be unique lowercase identifiers (letters, digits, hyphen,
underscore) starting with /. Built-in namespaces such as /help, /enable,
/listeners and /plugins are reserved. Invalid ABI, duplicate names, and
ambiguous commands cause a candidate to be rejected; for duplicates between
modules the first successfully registered module wins.

Flags:
- AID_PLUGIN_USER_CALLABLE: manual client command.
- AID_PLUGIN_PRIVILEGED: requires privilege at queue time and dispatch time.
- AID_PLUGIN_AI_CALLABLE: declares an operation intended for model invocation.
- AID_PLUGIN_AI_JSON_INPUT: explicit support for automatic invocation with
  a serialized JSON object instead of command-line arguments. Both AI flags
  are required. Existing ABI 1 plugins with only AI_CALLABLE are manual-only.
  The SDK layout is unchanged. New modules with the new flag require dev3
  or later.
- AID_PLUGIN_AI_RESTRICTED_READ: explicit AI-only privileged read; requires
  dev9 and the per-plugin policy and transport restrictions above.

For AI operations, supply a JSON schema with a flat object, properties of
type string, integer, number or boolean, an explicit required array and
additionalProperties:false. Optional descriptions and min/max constraints
are supported; string lengths are conservatively checked in bytes. Nested
objects, arrays and unsupported keywords are excluded from the tool catalog.
Use lowercase command names starting with an ASCII letter or underscore
(after the slash). The daemon serializes the validated object into the same
AIDPluginIO input buffer. A dual-purpose operation must handle both formats.
Never advertise mutating operations. Keep sensitive reads out of the catalog
by default; only the explicitly restricted, policy-gated read flag permits
privileged AI access.
  
All native modules are trusted executable code, not sandboxed processes.
Constructors can run at dlopen time before descriptor validation; ABI and
permission checks cannot make a malicious module safe. A misbehaving
module can crash or hang the process. Keep AID under a least-privilege account
where possible and only install locally reviewed modules. For third-party
untrusted plugins, a future out-of-process protocol would be appropriate.

## Memory correction

The older auto-chunker could choose a boundary close to its starting offset
and rewind overlap into the same UTF-8 character. That allowed an allocation
loop with no forward progress. This revision chooses a more useful boundary,
uses the final remaining span directly, bounds overlap, guarantees forward
progress, and rejects requests needing more than 4096 chunks. It also handles
failed chunk allocations. This fixes a reproducible defect, but does not
establish that it caused every historical OOM event on Jakku.

## Tests

```sh
make test-chunk
make test-plugins
make test-weather
make test-ai-tools
make test
```

The Python test scripts target Python 3.6 or later and use only the standard
library. They include a threaded HTTP server fallback for Python 3.6.
Use `make PYTHON=python3.11 test` to select another installed interpreter.
Python is not required to build or run the daemon or native plugins.

Normal make test includes the existing encrypted UDP, serial, UNIX,
listener-management and provider concurrency regressions. The new test uses
a local mock provider and does not need a real API key or network service.

This checkpoint was built with upstream json-c 0.16 and 0.13.1 development
headers and the installed real libjson-c 0.16-compatible runtime. The actual
0.13.1 runtime still needs validation on Jakku. UNIX socket creation is blocked in
the test environment; use the default test settings on the target system
to exercise UNIX and full multi-listener behavior.

## Automatic AI tools (dev4)

Install the updated daemon and weather.so 0.2.0 (the module from dev3 can
be reused). Set the following
in the global section of aid.conf and restart:

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
ai_tools_enabled=true
```

The last option defaults to false. Both Gemini generateContent and standard
OpenAI-compatible Chat Completions can use automatic tools. The configured
model and endpoint must support the relevant tool protocol. Manual commands
continue working with either setting or any provider. If your model does not
support tools, set ai_tools_enabled=false.

Example for an OpenAI-compatible endpoint (choose a tool-capable model):

```ini
provider=GPT
model=YOUR_TOOL_CAPABLE_MODEL
provider_base_url=https://api.openai.com/v1
provider_endpoint=chat/completions
```

Use credentials appropriate for your chosen provider. Gemini configuration
is unchanged.

```text
AID> What is the weather forecast for ZIP code 26452?
AID> Will I need an umbrella in Rosendale, New York tomorrow?
AID> /weather 26452
AID> /plugins status
```

For a normal AI prompt, AID advertises eligible operations, validates each
model-requested call, runs the existing plugin callback without holding the
registry or session mutex, and returns the result to the configured provider
for the final answer. Gemini preserves the original function-call turn and
metadata; Chat Completions replays an assistant tool-call message followed by
one role=tool result per matching tool_call_id. AID rejects duplicate IDs,
incomplete calls and oversized batches before dispatch. At the budget limit
the OpenAI-compatible request sets tool_choice=none.
Multiple calls are supported, with a maximum of 32 declarations and four
calls per provider tool conversation (including rejected calls). Only the
final synthesis step of an auto-chunked request can use tools. Both adapters
cap HTTP request and response bodies at 1 MiB. Ordinary privileged operations are never advertised or executed by the
model, even in AID# mode. Explicit restricted reads are available only with
per-plugin opt-in and authorization checks (see above). A plugin disabled
after advertisement is rejected before callback dispatch.

Automatic tool execution increases provider round trips and can consume
additional API quota. Use a client timeout of at least 180 seconds for
testing. Tool results are untrusted external data; only install approved
read-only modules and enable automatic tools on an appropriately restricted
listener network. Logs identify tool dispatch without recording raw arguments
or result contents.

Provider protocols: [Gemini function calling](https://ai.google.dev/gemini-api/docs/function-calling),
[OpenAI Chat Completions](https://platform.openai.com/docs/api-reference/chat/create).

```sh
make test-ai-tools
```

The mock tests exercise actual UDP dispatch, both providers, function IDs,
Gemini thought signatures, duplicate and malformed Chat Completions calls,
multiple calls, invalid arguments, disabled and privileged tools, call budget,
upstream failure and ordinary/manual fallback. No API key or paid quota is
needed for these tests. Real Gemini automatic tool calling was verified on
Jakku with weather 0.2.0 in dev3. Dev4 is mock-tested; live OpenAI-compatible
provider support and UNIX/serial tests still need target-system verification.

## Roadmap

1. Native module foundation and weather direct commands: tested on Jakku.
2. Gemini automatic tool calling: verified on Jakku in dev3.
3. DaemonContext and worker-flow ownership cleanup: dev3a.
4. OpenAI-compatible tool adapter using the same registry: dev4, mock-tested.
5. LDAP authentication worker: verified on Jakku; released as 0.5.0.
   See [README-LDAP.md](README-LDAP.md).
6. [Maps](plugins/maps/README.md): 0.5.1-plugin-dev1, mock-tested; live provider
   validation pending.
7. [Calculator](plugins/calculator/README.md): 0.5.1-plugin-dev2; local
   scientific math and unit conversion, ABI and automatic dispatch mock-tested.
8. [Recipes](plugins/recipes/README.md): 0.5.1-plugin-dev3; local searchable
   library, serving-size scaling and metric units, ABI and AI dispatch mock-tested.
   Dev4 adds opt-in TheMealDB and Wikibooks search, source status and links,
   with offline behavior preserved. Dev5 adds numbered online selection,
   bounded source details and opt-in persistent shared UUID bookmarks.
9. [DNS](plugins/dns/README.md): 0.5.1-plugin-dev6; read-only record lookups,
   IPv4/IPv6 reverse DNS, SRV, TTLs, response codes and bounded UDP/TCP
   transport with automatic AI dispatch.
10. [LDAP administration](plugins/ldap/README.md): 0.5.1-plugin-dev9; separate
    privileged read-only directory queries, system or independent config,
    schema discovery, local UNIX or explicitly enabled legacy encrypted UDP.
    Dev9 adds optional privileged AI reads and relative DNs. Keep
    authentication in the core LDAP worker; no plaintext UDP or serial.
    LDAP admin dev1 adds confirmed local add/metadata modification;
    dev2 adds separately gated rename, single-entry delete and additive custom
    AD/OpenLDAP schema definitions. Stronger transport remains a future task.
11. [Web search](plugins/web/README.md): web-search-dev1 adds SearXNG search,
    source links, numbered session results, public business contact searches
    and Gemini tool dispatch. Dev2 adds opt-in public HTTPS page retrieval
    with numbered text sections, automatic webopen, address/redirect checks
    and bounded transfers. Dev3 adds confirmed server file downloads to a
    private directory, download quotas, SHA-256, optional AI proposals and
    privileged transport policy. Dev4 adds optional client TCP/TLS transfer through the daemon-owned manager.
    Dev5 isolates transfer startup failures from main daemon operation.
12. Network: bounded diagnostic operations, with authorization and allowlists
    before adding active probing.

Future optional modules: market-data/watchlist tools, paper-trading analysis
and probability/odds calculations. No brokerage or wagering execution is
planned for the initial plugin expansion.

Live unloading and full rolling history redesign remain outside this checkpoint.

LDAP admin dev2: see [confirmed record administration](plugins/ldap/README.md#confirmed-record-administration-04x) for the default-off local write operation and test instructions.

### Optional ABI-1 file transfer tail (web-search-dev4)

AIDPluginIO now has a manual-only, borrowed offer_file callback and
file_context, available only for privileged encrypted UDP with explicit
TCP/TLS configuration. Check struct_size >= sizeof(AIDPluginIO) before
accessing the new tail. For the previous authorization-generation tail,
check AID_PLUGIN_IO_AUTH_SIZE rather than sizeof(AIDPluginIO); older binaries
and hosts continue to support the existing ABI. The callback duplicates a
read-only descriptor and returns a one-time offer, never executes a file.
Do not expose it to AI or retain its pointers. See plugins/web/README.md.
