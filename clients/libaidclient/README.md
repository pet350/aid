# libaidclient 0.1.1

AID's native client transport library, by Peter Talbott, assisted by OpenAI.
The daemon remains independent. The client transport milestone extracts UDP, AID1 encryption, UNIX socket
and POSIX serial transport into a reusable C11 library. Neither Qt, GTK, GLib, LDAP nor an AI provider SDK is
needed. The only non-system library dependency is OpenSSL libcrypto.

## Build and install

From the repository root:

    make libaidclient
    make PYTHON=python3.11 test-libaidclient
    make PREFIX=/usr install-libaidclient

Or from `clients/libaidclient`: `make`, `make test`, `make install`.
Builds create `libaidclient.a` and `libaidclient.so.0.1.1` with SONAME
`libaidclient.so.1`. The install target puts the public header under
`PREFIX/include` and the libraries under `LIBDIR` (default
`PREFIX/lib`); use `LIBDIR=/usr/lib64` on hosts where appropriate.
`DESTDIR` is supported. For a shared installation, refresh the system
loader cache if required by your distribution.

The text client automatically builds and statically links the library
when compiled from its existing directory. It does not require a
system-wide shared-library install and keeps its existing command line,
with additional serial options.

## Minimal C API

The public header is self-contained and supports C++ linkage.

```c
#include <aid_client.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    AidClientOptions options;
    aid_client_options_init(&options);
    options.host = "jakku.gigaware.lan";
    options.port = "5556";
    options.master_key = getenv("AID_MASTER_KEY");
    options.timeout_seconds = 120;
    AidClient *client = aid_client_create(&options);
    if (!client) return 1;
    int status = 1;
    if (!aid_client_connect(client)) {
        char *reply = aid_client_exchange(client, "/version");
        if (reply) {
            puts(reply);
            aid_client_free_response(reply);
            status = 0;
        }
    }
    if (status) fprintf(stderr, "%s\n", aid_client_last_error(client));
    aid_client_destroy(client);
    return status;
}
```

After installation: `cc example.c -laidclient -o example`.
For a local static build:
`cc example.c -Iclients/libaidclient/include clients/libaidclient/libaidclient.a -lcrypto -o example`.

Select `AID_CLIENT_UNIX` and set `unix_path` for a local plaintext UNIX
socket, or `AID_CLIENT_UDP_PLAIN` for explicitly selected plaintext UDP.
The default is AID1 UDP, with no default key. The library copies the
connection strings and clears its own key copy at destruction. It does not
read configuration/environment, display prompts, or write logs.

## Serial transport (0.1.1)

Use a direct null-modem RS-232 cable, or a suitable USB/UART adapter with
matching voltage levels and wiring, between the two endpoints. Configure
the daemon listener with matching settings and newline delimiters, e.g.:

```ini
[listener:serial-controller]
type=serial
enabled=true
device=/dev/ttyUSB0
baud=115200
data_bits=8
stop_bits=1
parity=none
encryption=true
terminator=\n
response_terminator=\n
```

Use the actual device at **each** end. The library opens the client device
with POSIX termios, raw mode, no flow control, close-on-exec, and a
nonblocking, advisory exclusive lock for cooperating client processes. It
restores local terminal settings on normal close. Other programs must not
share the device. Supported baud rates match AID (1200, 2400, 4800, 9600,
19200, 38400, 57600, 115200 and 230400 if available); 8N1 is recommended
for UTF-8. Both ends must use the same settings.

The original `AidClientOptions`, initializer, and SONAME stay unchanged,
so existing binaries can still use 0.1.1 without recompilation. Serial has
its own options initializer and creation function, returning the **same**
opaque handle and using the existing connect/send/receive/exchange API:

```c
AidClientSerialOptions options;
aid_client_serial_options_init(&options);
options.device = "/dev/ttyUSB0";
options.master_key = getenv("AID_MASTER_KEY");
options.timeout_seconds = 120;
AidClient *client = aid_client_create_serial(&options);
```

Default serial mode is AID1 encryption. Explicitly set
`options.transport = AID_CLIENT_SERIAL_PLAIN` only for ordinary plaintext
testing. Requests are limited to 1 MiB of text before encryption; responses
are capped at 1 MiB of text. AID1 frames are read until a newline (not a
quiet period) and then decrypted. Plaintext multiline responses use the
existing 250 ms idle framing heuristic and must end with a newline;
long gaps can still make plaintext framing ambiguous. Encrypted serial
writes and receive waits have bounded timeouts and cancellation checks.

A UART is not a socket: closing a local file descriptor does not reliably
tell the daemon that the peer has left. The low-level API performs no
automatic login/reset or memory negotiation. The text client explicitly
requests /disable and /session memory clear at startup and waits for
logout acknowledgement on a normal privileged exit. After an uncertain
exchange, cable removal or unclean client exit, reset the server listener
from another authorized administrative connection before reusing it.
These precautions do not eliminate AID1 replay/impersonation risk.

Restricted LDAP plugin reads, writes/schema, and TCP client downloads
remain subject to their existing transport restrictions. The separate
authorization stage will address serial-specific policy and lifetime;
there is no expansion of plugin privileges in this release. Extended
client memory/summaries and TCP delivery are not enabled over serial in
the CLI yet. Ordinary daemon conversation history works on the serial
session.

## Lifecycle and threading

- Use one opaque `AidClient` per independent conversation/socket.
- One worker owns a handle at a time: send one request, then receive its
  response. Different handles can run concurrently. No library-created
  background threads or global stop flag.
- The eventual Qt GUI can call this blocking API on its own worker thread;
  never call the blocking functions on the GUI thread.
- UDP uses a connected socket, retaining the same local source port for
  daemon session identity. Connect itself does not negotiate with the daemon.
- The UNIX protocol retains newline request framing and the existing
  250 ms response quiet period, not a new length-prefixed protocol.
- A receive/serial-send cancellation callback runs on the calling worker, normally
  checked every 100 ms. It may consult a thread-safe application flag;
  it does not interrupt DNS resolution, connect, or socket sends.
- After a timeout, cancellation, partial write or malformed response,
  disconnect before another request. The old protocol cannot correlate
  late replies; the API does not silently retry.
- Returned responses are NUL-terminated and owned by the caller; use
  `aid_client_free_response`. Diagnostics are owned by the client handle.
- `aid_client_socket_fd` is a borrowed POSIX descriptor for the existing
  TLS-download adapter. Never manipulate it or do direct I/O on it.

## Security and scope

The transport is wire-compatible with AID1, which uses AES-256-CBC but
does not authenticate or protect packets from replay. It is not a
replacement for an authenticated encrypted network transport. Do not
send administrative credentials over plaintext UDP; use a local private
UNIX socket or independently protected link. Never send credentials over plaintext
serial either. The high-level text client
continues enforcing its existing explicit legacy authentication opt-in.
The low-level library sends caller-supplied protocol messages; it does not
implement the interactive authentication policy by itself.

This milestone does not yet move authentication state/prompt negotiation,
encrypted conversation persistence, summaries or verified TCP/TLS download
logic into the library. Those remain in the working text client as before.
They are the next extraction stages before a full-featured GUI. No daemon
or plugin ABI changes, and no Windows build support yet.

The test exercises the public shared-library ABI, copied options, plaintext
and encrypted UDP, source-port stability, reconnect, malformed replies,
input limits, timeout, cancellation, concurrent independent handles, and
UNIX split replies where AF_UNIX is available. Existing text-client, memory
and web-download integration tests exercise the static-link consumer.
