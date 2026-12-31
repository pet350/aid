# libaidclient 0.1.0

AID's native client transport library, by Peter Talbott, assisted by OpenAI.
The daemon remains independent. This first development milestone extracts
the working text client's UDP, AID1 encryption and UNIX socket code into a
reusable C11 library. Neither Qt, GTK, GLib, LDAP nor an AI provider SDK is
needed. The only non-system library dependency is OpenSSL libcrypto.

## Build and install

From the repository root:

    make libaidclient
    make PYTHON=python3.11 test-libaidclient
    make PREFIX=/usr install-libaidclient

Or from `clients/libaidclient`: `make`, `make test`, `make install`.
Builds create `libaidclient.a` and `libaidclient.so.0.1.0` with SONAME
`libaidclient.so.1`. The install target puts the public header under
`PREFIX/include` and the libraries under `LIBDIR` (default
`PREFIX/lib`); use `LIBDIR=/usr/lib64` on hosts where appropriate.
`DESTDIR` is supported. For a shared installation, refresh the system
loader cache if required by your distribution.

The text client automatically builds and statically links the library
when compiled from its existing directory. It does not require a
system-wide shared-library install and keeps its existing command line.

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
- A receive cancellation callback runs on the calling worker, normally
  checked every 100 ms. It may consult a thread-safe application flag;
  it does not interrupt DNS resolution, connect, or every send.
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
UNIX socket or independently protected network. The high-level text client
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
