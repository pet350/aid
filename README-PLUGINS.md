# AID 0.4.9-plugin-dev2

Development checkpoint derived from the 0.4.9 runtime-logging source archive.
The official 0.5.0 release remains reserved for completed LDAP authentication.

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
build and install. The example and weather .so files are NOT installed by ordinary make install. See
[weather plugin setup and commands](plugins/weather/README.md).
The install target installs the SDK header and creates the plugin directory.
The GitHub development branch retains the existing systemd service unit.
Back up a locally customized service before running make install (which
installs the packaged unit when present). You can also copy a compiled plugin into the
configured directory manually.

To build the minimal variant without native loading:

```sh
make clean
WITH_PLUGINS=0 make -j"$(nproc)" PREFIX=/usr
```

Always clean when changing build flags, prefix, or plugin directory.
AID still accepts existing config files without any plugin keys.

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

The registry mutex protects enable state and active-call counters.
The session mutex protects session state and authorization. No plugin callback
runs under either mutex or the listener mutex. No plugin callback runs on the
listener thread. Registered commands are not sent to Gemini or another
provider and plugin output is not added to chat history in this checkpoint.

## Writing a plugin

Use a shared library built for the daemon's CPU architecture and instantiate
a static, immutable AIDPluginDescriptor. Export exactly the SDK entry
function aid_plugin_get_descriptor; additional private symbols can be static.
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
- AID_PLUGIN_AI_CALLABLE: reserved metadata for future provider tool calling;
  it does not currently allow AI calls.
  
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
make test
```

Normal make test includes the existing encrypted UDP, serial, UNIX,
listener-management and provider concurrency regressions. The new test uses
a local mock provider and does not need a real API key or network service.

In the build environment used for this checkpoint, json-c runtime was present
but its development headers/pkg-config metadata were absent. A temporary
local header declaration shim was used only for test compilation against
the installed real libjson-c.so.5; it is not included in this archive.
Normal builds on your system require the regular json-c development package.
UNIX socket creation was blocked by the test environment, so the plugin suite
was run with AID_TEST_SKIP_UNIX=1. The full old multi-listener suite has not
been verified here. The default test setting still tests UNIX sockets.

Verified locally:
- Both WITH_PLUGINS=1 and WITH_PLUGINS=0 builds with the test shim, no warnings.
- Stored API key and AID1 crypto round trips.
- UTF-8 chunk forward progress and bounded pathological overlap.
- Plugin loading, invalid ABI/reserved command rejection, symlink and
  writable-file rejection, /help, privilege enforcement, enable/disable.
- Concurrent slow callback while status/disable remain available.
- Bounded responses, invalid output length and oversized argument rejection.
- Plaintext UDP and encrypted AID1 UDP plugin responses.
- Ordinary AI prompts still reach a loopback mock provider, while plugin
  requests do not.
- Compile-time disabled loading rejects enabled config.

## Roadmap

1. Validate this native module foundation on OpenSUSE and Jakku.
2. Weather.so direct commands and bounded geocoding/forecast networking are
   implemented in plugin-dev2. Validate with live Open-Meteo on the VM.
3. Provider-agnostic AI tool dispatch; advertise only enabled, authorized
   AI-callable operations, validate inputs, cap calls and return tool results.
4. Maps, recipes and other independent modules.
5. Complete LDAP authentication before identifying a build as official 0.5.0.

AI-initiated plugin calls, live unloading, full rolling history redesign and
LDAP authentication are not implemented in this build.

## Weather module (dev2)

Build explicitly with `make plugin-weather`, then install with
`make PREFIX=/usr install-weather-plugin` while AID is stopped. With an
existing ABI 1 daemon, no daemon rebuild is necessary. The weather module
adds no core dependency. It passed the mock HTTP/ABI and real daemon UDP
regressions; live Open-Meteo HTTPS testing remains to be performed on the VM.
See [the weather module README](plugins/weather/README.md) for commands,
limits, debugging and upstream service terms.
