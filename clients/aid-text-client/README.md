# AID Text Client 0.1.11

Small native C client for AID, by Peter Talbott (assisted by OpenAI).
This release builds on the supplied 0.1.2 client with selectable terminal
colors, a prompt-aware /enable flow, local UNIX socket support and optional
extended conversation memory.

## Build and install

Requires a C11 compiler, make, pkg-config and the OpenSSL development
headers/library. GTK, GLib, VTE and LDAP client libraries are not required:
AID itself performs LDAP authentication. Build from the full AID repository;
the client shares portable C code with the daemon in `../../common/`.
Version 0.1.11 automatically builds and statically links the native
[libaidclient](../libaidclient/README.md) transport library. Existing
command line options, memory, authentication and file delivery remain the same.
On openSUSE, install gcc, make,
pkg-config and libopenssl-devel if needed.

    make clean
    make -j$(nproc)
    ./aid-text-client --version
    make PREFIX=/usr install

Run the regression suite (Python 3 for tests only):

    make PYTHON=python3.11 test

The UDP tests use loopback fixtures, real AID1 crypto and pseudo-terminals.
The UNIX test is skipped if the execution environment prohibits AF_UNIX.
The suite covers authentication success, denial, cancellation, external
termination during password entry, legacy password login, history, backspace,
color changes and refusal to send credentials on unsafe transports.

## Connect

Encrypted UDP (AID1) remains the default. Supply the shared transport key
via AID_MASTER_KEY or the existing --key option (the latter may be exposed
in shell history and process listings).

    aid-text-client --host aid.example.org --port 5556 --timeout 30 --encrypt

Plaintext UDP for ordinary chat and command testing:

    aid-text-client --host aid.example.org --port 5555 --timeout 30 --no-encrypt

Local UNIX socket (no AID1 encryption, default newline framing):

    aid-text-client --socket /run/aid/aid.sock --timeout 60

Serial (requires a matching configured AID listener; device names may differ
between the two hosts):

```sh
# supply AID_MASTER_KEY securely in the environment before starting
./aid-text-client --serial /dev/ttyUSB0 --baud 115200 --encrypt --timeout 120
# ordinary plaintext chat/testing only
./aid-text-client --serial /dev/ttyUSB0 --baud 115200 --no-encrypt
```

Serial defaults to 115200 8N1. Use `--data-bits 7|8`, `--stop-bits 1|2`,
and `--parity none|even|odd` if needed. Serial options cannot be combined
with `--socket`, `--host`, or `--port`. Newline framing is required.
Encrypted serial requires the same AID master key. Existing /enable
authentication is available only with encryption and explicit
`--allow-legacy-ldap` on an independently protected link (and the daemon's
existing authentication settings). LDAP plugin restricted access remains
unchanged; no serial TCP downloads or extended client memory yet.

The daemon identifies a serial session by its listener rather than by
client connection. The CLI explicitly logs out any previous session and
clears its daemon memory on startup, then waits for logout on normal
privileged exit. After an uncertain exchange or unexpected disconnect,
reset the daemon listener before reconnecting. See
[libaidclient serial notes](../libaidclient/README.md#serial-transport-011).

The UNIX socket must be the daemon's trusted local socket; use an SSH
session to the daemon host for remote administration. The current daemon
UNIX protocol has no response length prefix: like AID's Python admin
console, the client collects response chunks until a 250 ms quiet interval.
This prototype works best with local sockets, not delayed/forwarded streams,
and supports replies up to 1 MiB. It expects both configured terminators
to be newline and listener encryption disabled. A framing change belongs
in a future coordinated daemon/client protocol revision.

One socket is retained for the life of the client. UDP uses a connected
socket to receive only from the selected peer; this is not cryptographic
authentication and doesn't address AID1 integrity/replay limitations.
Requests exceeding the datagram size limit are rejected locally. On a
failed exchange, exit rather than risk interpreting a delayed reply as
another request's response. Reconnect to start a new session.

## Extended conversation memory

Memory is independent of the Up/Down line editor history. The daemon always
applies its own configured short-term limits. Enable the client's optional
extended memory with `--memory` or `/memory on` (ordinary user mode only).
The client keeps successful ordinary chat turns and sends a bounded selection
of recent and keyword-relevant older turns, replacing the daemon's context
for that request. This also works if the daemon accepts a new UDP session
with a changed source port. No session identity or privileges are restored.

    aid-text-client --host aid.example.org --port 5556 --encrypt --memory

| Option | Default | Range |
| --- | --- | --- |
| --memory-turns | 500 | 1–4096 turns |
| --memory-bytes | 4194304 | 1024–16777216 bytes |
| --context-bytes | 8192 | 0–8192 bytes |

The first local storage limit reached wins. A very large single turn is
skipped. The context budget is separate from storage and may be reduced to
fit a UDP packet; a zero context budget sends no past turns. The current
request is separate. Keyword selection is a lightweight heuristic, not
semantic search or model-generated summaries. An older fact is not
guaranteed to be selected. Ordinary keyword recall uses no extra provider calls.
The client negotiates the memory protocol with the daemon and uses normal
chat if it is unsupported. Plaintext UDP cannot use extended memory.
Privileged chat, authentication, slash commands and failed responses are
not added to client memory.

For persistence across clean exits and reconnects:

    aid-text-client --host aid.example.org --port 5556 --encrypt \
        --memory-file "$HOME/aid-chat.memory"

This option enables extended memory, loads an existing encrypted file and
saves on a successful clean exit. Since 0.1.7 all newly saved conversation
files are encrypted with AES-256-GCM via OpenSSL, including their title,
UUID, summary, remembered facts and raw turns. Each file is mode 0600
(no symbolic links or hard links) and is saved using atomic replacement.
No plaintext temporary file is written. Use a private directory, not
Android shared storage, and do not commit chat files to Git. Ordinary
chat may still be sent to the configured AI provider; never type passwords
or other secrets into ordinary chat.

| Local command | Purpose |
| --- | --- |
| /memory status | Show local storage, limits and negotiated protocol |
| /memory on | Enable extended memory |
| /memory off | Disable and clear local RAM only; leave any saved file intact |
| /memory clear | Clear local memory, configured saved file and current daemon session |
| /memory save | Save encrypted conversation now |
| /memory restore, /memory load | Reload the selected saved conversation; discard unsaved changes |
| /memory restore UUID, /memory load UUID | Switch to a saved conversation without restarting |
| /memory restore TITLE, /memory load TITLE | Switch by exact unique authenticated title (spaces allowed) |
| /memory --help | Display local memory commands and restore syntax |
| /memory uuid | Show conversation UUID and title |
| /memory name NAME | Change the conversation title (save to persist) |
| /memory list | List encrypted conversations in --memory-dir |

`/session memory` reports daemon history separately;
`/session memory clear` clears only that current daemon session.
Use `--no-memory` to disable client memory at launch. Memory does not
automatically reconnect on timeout; start another client with the same
private file to resume previously saved ordinary chat. A crash before
saving may lose recent local turns.

### Working summaries and explicit facts (0.1.6)

The independent client summary is useful when client-owned context replaces
daemon history. With `memory_summary_enabled=true` on the daemon, use
`/memory summarize` in user mode to explicitly make one additional AI
request for the oldest half of retained turns. Turn on automatic summaries
with `--memory-summary` (also enables extended memory). Automatic triggering
uses 24 turns, clamped to the local turn limit, or 75% of the history byte
budget, with at least two complete turns. The server rate-limits explicit
client summary calls to one per five seconds per transport session; after
an unsuccessful automatic attempt the client waits eight retained turns.
No automatic provider retries or AI tools are used by summary requests.
Ordinary failures retain history; a network timeout still ends the exchange
rather than risk using a delayed response as a new reply. If you enable
summaries, use a longer timeout to allow both provider calls.

```sh
aid-text-client --host aid.example.org --port 5556 --encrypt --timeout 240 \
    --memory-file "$HOME/aid-chat.memory" --memory-summary
```

Additional local commands:

| Command | Purpose |
| --- | --- |
| /memory summary | Display the current client summary |
| /memory summarize | Explicitly compact older turns (extra AI request) |
| /memory remember TEXT | Store an explicit fact, up to 512 printable bytes |
| /memory facts | List facts with numeric IDs |
| /memory search TEXT | Case-insensitive substring search of facts, summary and up to 10 recent matching turns |
| /memory forget ID | Remove that explicit fact |

Example: `/memory remember The sample inventory label is cobalt`.
Facts are stored in a separate bounded table (64 entries, approximately
33 KiB of storage); they are not summarized or silently evicted. Forgetting
a fact removes its explicit entry, not references in the transcript, summary,
or the provider's records. Use /memory clear to clear all local layers, the
configured file, and the current daemon history.

The client summary is capped at 2048 bytes, and only successful compression
discards the selected raw turns. At most half of the per-request context
budget is available to summary and keyword-prioritized facts together;
remaining space is reserved for recent/relevant raw turns. Consequently not
every stored fact or even a large summary is guaranteed to fit, particularly
with smaller context budgets. This is not semantic indexing. Fact matching
uses simple words. Summary generation never happens in privileged mode;
the separate protocol is only accepted over encrypted UDP or local UNIX
in user mode. AID1 itself still lacks integrity/replay protection.

With the default summary switch off, explicit facts and keyword recall
still work without extra AI calls. Saving summaries and facts uses the
same optional encrypted storage as raw history.

### Named, encrypted conversations (0.1.7)

Create a new conversation in an owner-only directory (created mode 0700 if
absent). Every new conversation gets a random version-4 UUID; the filename
is the UUID followed by `.aidmem`. Its title is encrypted, not part of the
filename.

If you created the directory yourself, ordinary `mkdir` may give it
mode 0755. AID refuses that directory until you explicitly make it private:

```sh
mkdir -p "$HOME/.aid-conversations"
chmod 700 "$HOME/.aid-conversations"
```

AID creates a missing final directory automatically, but its parent must
already exist. It does not change permissions on existing directories;
0.1.8 reports the specific reason a path was refused. The final directory
must be a real directory owned by the running user, not a symbolic link.


```sh
aid-text-client --host aid.example.org --port 5556 --encrypt \
    --memory-dir "$HOME/.aid-conversations" --conversation-name "Inventory notes"
```

The client prompts for a separate **memory passphrase**, with confirmation
when creating a file or explicitly migrating a legacy file. It never uses
the UDP master key implicitly. Choose a strong unique passphrase, and keep
it somewhere safe: there is no password reset or recovery key. Set
`AID_MEMORY_KEY` for unattended tests or scripting instead of the prompt
(environment variables can be visible to other sufficiently privileged
processes); do not put the passphrase in command-line arguments. The
transport still uses its own existing key settings.

List saved conversations without contacting the daemon (up to 32 matching
UUID files per invocation; file titles are read only after authentication):

```sh
aid-text-client --memory-dir "$HOME/.aid-conversations" --memory-list
```

Copy a UUID from the list and restore:

```sh
aid-text-client --host aid.example.org --port 5556 --encrypt \
    --memory-dir "$HOME/.aid-conversations" --conversation UUID_FROM_LIST
```

The client also displays the UUID/title at startup. From 0.1.9 you can
switch to another saved conversation interactively without restarting:

```text
/memory list
/memory restore UUID_FROM_LIST
/memory load Inventory notes
/memory status
```

`load` and `restore` are aliases. Titles are exact and case-sensitive; no
quotes are needed for names containing spaces. If a title is ambiguous or
the bounded lookup exceeds 32 candidate files (4096 directory entries),
use its UUID instead. Direct UUID selection does not require scanning the
directory. The target must authenticate with the current memory passphrase.
Untrusted, corrupt, missing, or locked targets leave the active conversation
unchanged. A successful switch saves outgoing work, unless it is a new
empty untitled conversation, and clears the current daemon history. Bare
`/memory restore` reloads the already-selected file and discards unsaved
changes. UUID/title switching requires `--memory-dir`; plain
`--memory-file` still supports bare restore. See `/memory --help`, `/help`
or startup `--help` for the complete command reference.

Different conversations have independent facts, summary and raw turns.
Switching requires user mode; it does not restore privileges or LDAP
passwords, which are never part of a memory file. Starting with
`--conversation UUID` still works and creates a fresh daemon session. The
saved conversation is independent of the UDP source port. A persistent owner-only
`.lock` sidecar provides advisory exclusive access across cooperating local
clients; do not remove it while a client is running.

The v3 envelope uses AES-256-GCM with a fresh 16-byte random salt,
12-byte random nonce and 16-byte authentication tag on every save.
PBKDF2-HMAC-SHA256 (600,000 iterations) derives a separate 256-bit key from
the memory passphrase. The versioned header is authenticated and the entire
payload is verified before parsing. This is local file encryption, **not**
an upgrade to the legacy AID1 transport. The UUID filename, file size and
timestamps remain visible; plaintext can still exist in the running
client's memory, terminal scrollback, swap, or copies of earlier files.
The bounded save/load buffer is allocated temporarily on the client, never
on the daemon. File encryption adds no AI calls and no new dependencies.
Store within your private home directory; advisory locks do not coordinate
copies on different devices.

**Migrating legacy memory:** back up old owner-only v1/v2 plaintext files
securely before conversion. Ordinary load refuses plaintext rather than
silently accepting a downgrade. To explicitly migrate a trusted file:

```sh
aid-text-client --host aid.example.org --port 5556 --encrypt \
    --memory-file "$HOME/aid-chat.memory" --memory-import-legacy
```

Save or exit successfully to replace that file with encrypted v3. Remove the
migration switch thereafter. A failed authentication, import, or interrupted
network exchange does not overwrite the existing saved file on exit.
Backup copies of legacy files remain plaintext; protect or remove them
as appropriate. Earlier clients cannot read v3 files.

## LDAP authentication

Compatible with AID 0.4.9-ldap-dev1/dev2. The server controls whether it
uses LDAP or the older local enable password hash. The client interprets
the server's prompt and drives the corresponding protocol automatically.

    AID> /enable
    Username: example-user
    Password:
    Privileged mode enabled.
    AID# /sessions
    AID# /disable
    User mode.
    AID>

Password input is not echoed, recorded in command history or accepted via
the command line or stdin pipe. Enter an empty value, Escape (in the
authentication prompts) or Ctrl-C to cancel; the client sends /auth cancel
during LDAP authentication. Backspace and Ctrl-U work during password
entry. The username is not added to history either.

Normal /enable with LDAP enabled sends the explicit username/password frames
over the same socket; only AID decides actual privilege. The client does
not ask LDAP directly or require LDAP libraries. Older local-password AID
instances are supported via the daemon's legacy password-required response.
For both methods the interactive flow replaces inline /enable PASSWORD;
raw credential commands are refused and excluded from history. Credentials
are refused on plaintext UDP, even when talking to an older AID daemon.

**Prefer the local UNIX socket over SSH for real credentials.** AID1 uses
AES-256-CBC with PBKDF2-SHA256 and does not provide authenticated encryption,
message integrity or replay protection. For isolated, independently
protected links only, explicitly opt in on both sides:

- AID daemon [ldap]: allow_legacy_encrypted=true.
- Client: --allow-legacy-ldap on an encrypted listener.

    aid-text-client --host aid.example.org --port 5556 --timeout 60 \
        --encrypt --allow-legacy-ldap

The transport key is separate from the LDAP username/password. Never put
LDAP passwords in command-line arguments or environment variables. Avoid
typing raw credentials at the ordinary chat prompt. Authentication input
is kept in transient buffers, and password buffers and the protocol frame
are explicitly wiped after use. Ctrl-C, Ctrl-D and external SIGINT/SIGTERM
restore terminal settings; as with any terminal program, SIGKILL cannot
perform cleanup. On ordinary quit, a best-effort /disable is sent if the
client is privileged.

## Select terminal colors

The original upload's yellow input and red response colors are retained.
The prompt and error colors are independently selectable.

| Role | Default | CLI option | Environment variable |
| --- | --- | --- | --- |
| Prompt | yellow | --prompt-color | AID_CLIENT_PROMPT_COLOR |
| Input | yellow | --input-color | AID_CLIENT_INPUT_COLOR |
| Output | red | --output-color | AID_CLIENT_OUTPUT_COLOR |
| Error | bright-red | --error-color | AID_CLIENT_ERROR_COLOR |

Named ANSI colors and quoted #RRGGBB values are accepted. Example:

    aid-text-client --host aid.example.org --port 5556 --encrypt \
        --prompt-color '#9F4CED' --input-color yellow --output-color cyan

Set defaults in your shell profile if desired:

    export AID_CLIENT_PROMPT_COLOR='#9F4CED'
    export AID_CLIENT_INPUT_COLOR=yellow
    export AID_CLIENT_OUTPUT_COLOR=cyan
    export AID_CLIENT_ERROR_COLOR=bright-red
    export AID_CLIENT_COLOR=auto

Precedence: built-in defaults, environment, command-line options, then
interactive changes. Interactive changes are session-only; the shell
profile makes startup choices persistent.

List available colors:

    aid-text-client --list-colors

Inside the client, change any role without restarting or sending a server
command:

    /colors
    /color
    /colors --help
    /colors list
    /colors input bright-green
    /colors output cyan
    /colors prompt #9F4CED
    /colors error bright-red
    /colors mode never
    /colors mode auto

Use --color auto|always|never or --no-color. Auto hides ANSI color codes
when the output is redirected, TERM is dumb or NO_COLOR is set. Always
explicitly enables SGR sequences (including in redirected output); never
disables them. Cursor movement for interactive line editing is separate.
The terminal must support true-color ANSI SGR to display RGB accurately.

## Editing and commands

Up/Down navigate the previous 100 regular commands (oversized pasted input is not retained); Left/Right and Home/End move
within the current line, Backspace/Delete edit it, and Ctrl-U clears the
line. The editor is byte-oriented, not a Unicode grapheme-aware editor.
The client owns the AID> / AID# prompt. It strips standalone trailing
prompt markers from slash-command replies, not from ordinary AI chat.

- /quit, /exit: exit the client.
- /color, /colors: local color settings (both spellings accept the same arguments).
- /enable: server-driven authentication.
- /auth cancel: cancel an outstanding authentication exchange.
- /help: fetches the daemon command reference and appends a separate local
  text-client command section, including color settings, memory and exit commands.
- /status, /sessions, /plugins, /weather and other daemon commands: forwarded
  unchanged to AID.

## Source organization

- main.c / main.h: AppContext, options, main loop and session state.
- colors.c / colors.h: validated palette, RGB, local color commands.
- memory.c / memory.h: bounded context negotiation, retention and recall.
- memory_file.c / memory_file.h: optional private transcript storage.
- ../../common/: shared bounded turn storage and versioned context protocol.
- transport.c / transport.h: connected UDP, UNIX and serial exchanges via libaidclient.
- auth.c / auth.h: prompt-aware enable flow and reply display.
- line_editor.c / line_editor.h: terminal editing and protected password entry.
- crypto.c / crypto.h: existing compatible AID1 format, checked allocations
  and derived key cleanup.
- VERSION: release version used by the build.

## Changes from the supplied client

- Preserve native C, the existing AID1 packet format, persistent session and
  line history.
- Replace fixed colors and header-defined functions with a modular palette.
- Automatically negotiate LDAP or local-password prompts, with no-echo
  password entry and transport checks.
- Add optional local UNIX socket support.
- Remove the unused GTK/GLib build dependencies; link OpenSSL only.
- Add make test/install, source dependency tracking and VERSION-driven
  version string.

## TCP/TLS file downloads (0.1.10)

Use the opted-in Dev4 daemon, a verified server certificate and an existing
private 0700 directory. Configure --download-dir DIR, optionally --download-ca
FILE (otherwise system CA trust), and --timeout SEC. In privileged encrypted
UDP, use /webdownload URL and then /webdownload confirm ID client. This
receives a SHA-256-verified file on the same numeric TCP port without
overwriting local files. Legacy AID1 requires an independently protected
network. See ../../plugins/web/README.md for server setup and limits.
