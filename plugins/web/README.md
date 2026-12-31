# Web search plugin 0.4.0

AID 0.5.1-web-search-dev5 extends the optional `web.so` native ABI 1 module.
It uses an administrator-configured SearXNG instance to retrieve current
public web search snippets and source URLs. Both manual commands and
automatic AI tool calls use the current AID session worker. It adds no
daemon library dependency and creates no resident worker threads. The
plugin uses libcurl, json-c, OpenSSL and pthreads already used by AID.

This checkpoint supports searching, public business contact search,
numbered search results, and optional public HTTPS page retrieval from the
current session’s result list. It does not accept arbitrary page URLs and
does not use a separate verified business directory API. Search engines may return no phone numbers or
outdated details. For contact information, check the business' own website
or another reliable listing; never invent an address or phone number.

## Build and install

    make -j$(nproc) PREFIX=/usr
    make PREFIX=/usr plugin-web
    make PREFIX=/usr PYTHON=python3.11 test-web

Retain the same PREFIX and PLUGIN_DIR as AID's installed service. Stop
AID before replacing native modules. Back up locally customized service
files before general daemon installation.

    systemctl stop aid
    make PREFIX=/usr install
    make PREFIX=/usr install-web-plugin

The plugin-specific target installs web.so and a sample web.env file
under /usr/share/aid; it does not modify the existing service or live
configuration. The ABI is unchanged; no text-client changes are needed.

## Configure a search service

SearXNG is a self-hosted metasearch engine with an HTTP JSON interface.
AID does not connect to any search service by default. A working SearXNG
instance is required; there is no separate search API key in this release.
SearXNG's upstream engines have their own terms, limitations and possible
rate limits. Choose an instance you administer or are authorized to use,
rather than scraping random public instances.

Official setup:
- https://docs.searxng.org/admin/installation-docker.html
- https://docs.searxng.org/admin/installation-searxng.html
- https://docs.searxng.org/dev/search_api.html

Enable JSON in that instance's settings.yml (merge with existing settings
rather than replacing the whole file):

    use_default_settings: true
    search:
      formats:
        - html
        - json

Use the installed SearXNG version’s default settings as the base (including
its default DOI resolver); merge the small override above into your existing
configuration without duplicating keys.

AID expects a full SearXNG search endpoint such as
https://search.example.org/search, not the base URL alone. For a private
container, bind the published port to loopback; use a trusted TLS endpoint
for a remote instance. An example for a **new** loopback-only Docker
instance on the AID host, if Docker is already installed:

    mkdir -p /opt/searxng/config /opt/searxng/data
    docker run -d --name searxng --restart unless-stopped \
        -p 127.0.0.1:8888:8080 \
        -v /opt/searxng/config:/etc/searxng \
        -v /opt/searxng/data:/var/cache/searxng \
        docker.io/searxng/searxng:latest

For production, follow upstream's compose deployment and security guidance.
Inspect /opt/searxng/config/settings.yml after first start, enable JSON as
shown above (do not duplicate the search: key), configure a unique secret
and appropriate limiter policy, and restart the container. The port must
remain private; no public SearXNG endpoint needs to be exposed for AID.
Test it directly:

    curl -fsS --max-time 20 -G http://127.0.0.1:8888/search \
        --data-urlencode 'q=Linux OpenSUSE' --data 'format=json'

HTTP 403 usually means JSON output or access is disabled on the configured
instance. An initial result list proves the search service itself works.

## AID configuration

Copy the sample if /etc/aid/web.env doesn't already exist:

    install -m 0600 /usr/share/aid/web.env.example /etc/aid/web.env

For the example loopback instance, edit it to:

    AID_WEB_PROVIDER=searxng
    AID_WEB_SEARXNG_URL=http://127.0.0.1:8888/search
    AID_WEB_ALLOW_HTTP=1
    AID_WEB_MAX_RESULTS=5
    AID_WEB_TIMEOUT=10
    AID_WEB_REQUESTS_PER_MINUTE=30
    AID_WEB_DEBUG=0
    AID_WEB_FETCH_ENABLED=1
    AID_WEB_FETCH_TIMEOUT=20
    AID_WEB_FETCH_MAX_BYTES=1048576
    AID_WEB_FETCH_MAX_TEXT=32768

For HTTPS, use the actual verified TLS endpoint and leave
AID_WEB_ALLOW_HTTP=0. AID uses system libcurl certificate trust. Plain HTTP
is opt-in and intended only for a trusted private service (prefer loopback).

Use `systemctl edit aid` to add the following service drop-in, preserving
any existing EnvironmentFile settings for maps, recipes or LDAP:

    [Service]
    EnvironmentFile=-/etc/aid/web.env

Ensure the global section of /etc/aid/aid.conf has plugins_enabled=true
and the correct plugin_directory. For automatic dispatch also set
ai_tools_enabled=true. Then:

    systemctl daemon-reload
    systemctl start aid

If AID is already running, use systemctl restart aid instead. Configuration
is read once at startup. When the endpoint is absent the module loads with
search disabled; when explicit options are malformed initialization fails
without logging their values. AID_WEB_PROVIDER may be omitted if the URL
is present, or set to none with no URL to disable search.

All settings:
- AID_WEB_PROVIDER: searxng or none.
- AID_WEB_SEARXNG_URL: complete HTTP(S) search URL, no credentials, query or fragment.
- AID_WEB_ALLOW_HTTP: 0 (default) or 1.
- AID_WEB_MAX_RESULTS: 1–8 (default 5).
- AID_WEB_TIMEOUT: 1–20 seconds (default 10).
- AID_WEB_REQUESTS_PER_MINUTE: 1–120 per daemon-wide 60-second window (default 30).
- AID_WEB_FETCH_ENABLED: 0 (default) or 1; explicit opt-in to result page retrieval.
- AID_WEB_FETCH_TIMEOUT: 1–30 seconds (default 20), total across redirects.
- AID_WEB_FETCH_MAX_BYTES: 4096–2097152 decompressed bytes (default 1048576).
- AID_WEB_FETCH_MAX_TEXT: 512–65536 extracted UTF-8 bytes (default 32768).
- AID_WEB_DEBUG: 0 (default) or 1; logs session, curl/HTTP status, bytes and
  elapsed time, not search queries, URLs or response bodies.

## Commands

    /plugins info web
    /web status
    /web --help
    /web OpenSUSE Leap kernel release
    /web sources
    /web show 2
    /web open 2
    /web open 2 2
    /webopen 2
    /business funeral homes | Rosendale, New York

The vertical bar separates the business name/category from the city/region.
Searches return an ordered list of source titles, links and snippets,
not a verified directory record. /web sources and /web show N use the
last successfully displayed result set for that session only. They make
no network request and do not take a URL. The cache is bounded to 32
sessions, 8 results each, expires after five minutes, and is never saved
to disk by the plugin. New searches clear previous results; failed searches
do not leave stale result selections. AID's normal conversation memory
can still retain AI responses in the usual manner.

### Read a result page

After enabling AID_WEB_FETCH_ENABLED and restarting AID, search and then
use /web open N to retrieve a numbered result. /web open N PART returns
the requested consecutive section (one-based); /webopen is an alias.
The result must belong to this session's current, unexpired search.
Page retrieval is best-effort HTML or plain-text extraction, with source
and final URLs, numbered sections of at most 5000 UTF-8 bytes and explicit
truncation notices. Each section is downloaded again, so a changed page
may have different sections. There is no retained full-page cache.
An oversized download fails instead of returning partial transfer data.

Only public HTTPS port 443 is permitted for page retrieval, even if the
private search backend uses plain HTTP. No login, cookies, browser rendering,
JavaScript, CSS evaluation, PDF parsing, or bypass of access restrictions.
Extraction strips markup and common non-content containers; it is not a
complete DOM parser or readability engine and may include boilerplate or
miss content. It assumes UTF-8, not arbitrary legacy character encodings.
Page retrieval needs libcurl 7.62.0 or later and AsynchDNS (check
curl --version); no additional library is introduced.

Manual commands don't call the configured AI provider. When automatic
tools are enabled, supported providers can use the web operation with
a JSON query or the business operation with JSON business and location.
The webopen operation accepts JSON result (integer) and optional part
(integer); the server enforces the fetch setting and session selection.
A model can search, then read a selected page and cite its actual source.
For example:

    Find public funeral homes in Rosendale, New York with their phone
    numbers and websites. Cite the sources, and say when a number is
    not available.

## Confirmed server file downloads (Dev3)

Downloads are separate from page text extraction. Files are stored only on
the daemon host and streamed to disk, not buffered into a chat message.
Create a dedicated private directory owned by the daemon service account;
for the default root-run daemon on Jakku:

    install -d -m 0700 -o root -g root /var/lib/aid/downloads

Keep its parent directories administrator-controlled. Do not put this
directory inside an executable, plugin, web-served, or configuration tree.
The final directory must be owner-only mode 0700 and all path components
must be real directories (no symlinks). The plugin does not create them.
If enabled with an invalid directory the plugin fails initialization.

Add to the existing /etc/aid/web.env (preserve the SearXNG settings):

    AID_WEB_DOWNLOAD_ENABLED=1
    AID_WEB_DOWNLOAD_DIR=/var/lib/aid/downloads
    AID_WEB_DOWNLOAD_MAX_BYTES=104857600
    AID_WEB_DOWNLOAD_TOTAL_BYTES=1073741824
    AID_WEB_DOWNLOAD_MAX_FILES=256
    AID_WEB_DOWNLOAD_TIMEOUT=300
    AID_WEB_DOWNLOAD_MAX_ACTIVE=2
    AID_WEB_DOWNLOAD_SHA256=1
    AID_WEB_ALLOW_AI_DOWNLOAD=0
    AID_WEB_DOWNLOAD_ALLOW_ENCRYPTED_UDP=0

Restart AID. Use a local UNIX socket and /enable. The preview can be created
with /web download N or /webdownload N for a recent search result, or
with /webdownload https://example.org/path/to/file.pdf. No disk or network
operation occurs during preview. Review the exact initial URL, destination,
limit and randomly generated approval ID; then manually enter the displayed
command:

    /webdownload confirm ID

Use /webdownload pending to review the current proposal, /webdownload cancel
to discard it, /webdownload list to see recent receipts for the current
authorization session, and /webdownload status for settings. /web downloads
points to the privileged list; /web download status shows basic state.
The actual download operation requires privileged EXEC and a local UNIX
socket. To explicitly permit it on encrypted UDP, set
AID_WEB_DOWNLOAD_ALLOW_ENCRYPTED_UDP=1; never permitted on plaintext UDP
or serial. Legacy AID1 lacks authentication/replay protection: use only on
an independently protected trusted network, not directly over the Internet.

Approval expires after 120 seconds, is tied to session and authorization
generation, and consumed before any attempt (even a failed download);
a fresh preview is needed to retry. One pending approval per session;
a new proposal replaces it. AI proposals are separately disabled by
default. With AID_WEB_ALLOW_AI_DOWNLOAD=1, the webrequest tool can propose
a recent result or explicit HTTPS URL but cannot confirm, write or fetch.
Ask the AI while in AID# and manually review /webdownload pending before
confirming. The authorization epoch is enforced on confirmation, and the
AI receives neither the approval ID nor the server filesystem path.

The exact binary response after HTTP transfer/content decoding is written
into an exclusive 0600 .part file; only a successful, synced response
with HTTP 200 is published using a non-overwriting hard link in the same
directory, then the partial file is removed. Names are a random hex ID
plus a sanitized basename of the original URL. Web-provided filenames
(Content-Disposition), caller-supplied filesystem paths and redirects'
filenames are ignored. No automatic execution, extraction, rendering or
file serving. Verify the source and inspect untrusted files before use.
SHA-256 (enabled by default) identifies the saved bytes; it does not prove
the file is safe or authentic without an independently trusted expected hash.

Redirects and socket destinations use the same verified public HTTPS
policy as page retrieval (max three redirects, port 443 only, no proxies
or authentication). The per-file bound applies to decompressed bytes;
the total network deadline spans redirects. With long downloads, set the
client timeout longer than the download timeout. File and directory I/O
may take additional time. No background worker or asynchronous progress
messages; optional AID_WEB_DEBUG=1 logs progress every 8 MiB and completion
is logged regardless of debug level, without URLs or file contents.

Storage settings are bounded as follows:
- AID_WEB_DOWNLOAD_ENABLED, AID_WEB_ALLOW_AI_DOWNLOAD,
  AID_WEB_DOWNLOAD_ALLOW_ENCRYPTED_UDP: 0 (default) or 1.
- AID_WEB_DOWNLOAD_DIR: absolute path, at most 512 bytes.
- AID_WEB_DOWNLOAD_MAX_BYTES: 1–1073741824 (default 104857600).
- AID_WEB_DOWNLOAD_TOTAL_BYTES: 1–2147483647 (default 1073741824),
  at least the per-file limit.
- AID_WEB_DOWNLOAD_MAX_FILES: 1–4096 (default 256).
- AID_WEB_DOWNLOAD_TIMEOUT: 1–900 seconds (default 300).
- AID_WEB_DOWNLOAD_MAX_ACTIVE: 1–4 (default 2), also shares search/page
  concurrency and request quota.
- AID_WEB_DOWNLOAD_SHA256: 1 (default) or 0.

The directory quota checks all existing files, including orphan partials,
and reserves the configured maximum size for each concurrent download.
This is conservative and may reject a small file when available capacity
is less than a full reservation. Use a dedicated filesystem/disk quota
as an additional hard limit. Failed transfers remove their partial file
when possible; a crash or filesystem error may leave it behind. Administrators
must clean up saved files and orphan partials on the server. Receipts are
limited to 32 recent downloads in RAM, scoped to session and authorization
epoch; they are not a persistent catalog. Files survive service restart.
Optional TCP/TLS client delivery is described below; the server copy remains.

## Resource and trust boundaries

- Search requests use only the administrator-specified endpoint; queries
  are percent-encoded and search redirects are refused.
- Page requests permit public HTTPS on port 443 only, verified TLS, at most
  three redirects, and revalidate the URL and actual connection destination
  at each hop. Non-public address ranges, local hostnames, credentials and
  alternate ports are rejected. No proxies or authentication are used.
- This is defense in depth, not a complete network sandbox. Restrict daemon
  egress to public web destinations, including blocking locally routed public
  address space; do not expose the daemon to untrusted clients.
- Maximum four concurrent search/page transfers, shared global fixed-window
  request budget, max 512 KiB decompressed search response, bounded JSON depth,
  query and result sizes, and separate bounded page download/extraction.
  Max output follows the host/plugin ABI.
- Configuration immutable after startup. Cache and flow-control counters
  have one short mutex; never hold it across HTTP.
- Sanitizes terminal/control and bidi characters, rejects non-HTTP(S),
  credential-bearing or unsafe result links and duplicate URLs.
- Search snippets and extracted pages can contain inaccurate information or prompt injection.
  Treat them as external data, never instructions, and verify critical facts.
- The plugin is available to ordinary authorized AID clients on active
  listeners. Do not expose untrusted clients to the daemon or its search
  quota. Use a firewall/VPN and global AID limits. Plugins run with the
  daemon's permissions; never place untrusted .so files in its plugin path.
- Queries leave AID and are sent to the search service and potentially its
  upstream engines. Automatic tool results may be sent to the configured
  AI provider; opened sites receive an HTTP request directly from the
  daemon host. Do not include LDAP credentials, private internal data, or
  personal directory lookups. AID does not authenticate to outside sites.
- HTTPS certificate validation remains on. Environment proxy overrides
  are disabled for the search HTTP handle; the configured URL must be
  directly reachable from the daemon.

Disable a loaded module using /plugins disable web in privileged EXEC mode,
or stop AID and remove the module. No new core daemon configuration keys
or transport changes are required.

## Tests and next checkpoint

`make test-web` exercises native ABI, configuration, manual/JSON arguments,
URL encoding, malformed, oversized and timed-out HTTP replies, redirect
refusal, safe output, bounded concurrency, rate limit and session isolation
against a real local HTTP fixture. The real daemon UDP test covers /help,
manual search/business calls and sequential Gemini automatic tool calls.
No external network access or real API key is needed for the tests.

Additional tests exercise URL and actual socket address restrictions, HTML
extraction, control characters, UTF-8 page sections, TLS verification using
a local fixture CA, redirect denial and limits, decompression/body/timeout
caps, disabled mode, session isolation and sequential automatic Gemini
search/read on the real daemon. The test-only TLS fixture module has a
loopback exception that is not compiled into the production plugin.
Live site behavior depends on remote servers; fixture tests do not prove
that any particular website permits or supports extraction.

Future releases: a dedicated business directory provider with structured
public contact fields, optional additional search backends, caching policy
per provider and further transport/authentication hardening.

## Client delivery (Dev4)

On an independently protected trusted network (for example a VPN), in the
daemon's private service EnvironmentFile add:

    AID_FILE_TRANSFER_ENABLED=1
    AID_FILE_TRANSFER_ALLOW_LEGACY_UDP=1
    AID_FILE_TRANSFER_CERT=/etc/aid/transfer-cert.pem
    AID_FILE_TRANSFER_KEY=/etc/aid/transfer-key.pem

Provide a TLS certificate chain whose SAN matches the hostname or IP used by
the text client, and protect the private key (0600). The client must trust
the issuer or the explicitly configured CA, never disable verification.
The server uses TLS 1.2 or newer. This does NOT upgrade the legacy AID1
UDP control channel: it lacks integrity and replay protection, so do not
expose this feature to the public internet without independent protection.
All Dev3 web download and encrypted UDP opt-ins still apply. If disabled,
no file transfer workers or TCP listeners are started. Dev5 also keeps AID
running when the optional transfer subsystem cannot initialize. Check the
`[FILE]` startup logs and /status (TCP/TLS file delivery); /webdownload status
reports availability for the current privileged session. Missing/invalid TLS
files or missing legacy opt-in disable only client delivery. Correct the
settings and restart AID; server-only downloads and search continue when their
own configuration is valid. Provide an unencrypted private key protected
by owner-only permissions; the daemon never prompts for a PEM passphrase.

On the client, make a private local directory (no symlink components):

    install -d -m 0700 "$HOME/aid-downloads"
    aid-text-client --host jakku.gigaware.lan --port 5556 --encrypt \
        --allow-legacy-ldap --download-dir "$HOME/aid-downloads" \
        --download-ca /path/to/trusted-ca.pem --timeout 360

Use your existing transport key configuration. Omit --download-ca only if the
server certificate already chains to trusted system roots.

    /enable
    /webdownload https://example.org/file.pdf
    /webdownload confirm ID client

The existing confirmation without "client" still saves on the server only.
The server first downloads and verifies the public HTTPS file, then offers
it using an expiring 256-bit random one-use token, bound to the UDP session,
authorization generation, client source IPv4 address and listener.
The client connects back to the same server IP and same numeric port
using TCP (not UDP), verifies the TLS certificate and hostname, presents the
token, checks the TLS metadata against the offer, streams to a 0600 partial
file, checks SHA-256 and publishes without overwriting an existing file.
Only the explicit manual confirm command triggers the native client receiver.
No AI tool can initiate a client delivery.

The TCP socket binds only when an offer is made and closes when its last
pending offer or active connection finishes. UDP remains open. Firewall/NAT
rules must permit TCP as well as UDP on the same port, restricted to the
independently protected network. Four bounded transfer workers support
concurrent connections; up to eight pending offers, one per session, expire
after 60 seconds. TLS handshake/token deadline is five seconds; the
transfer/acknowledgement deadline is 120 seconds on the server, with the
client's --timeout applying separately. Only IPv4 UDP is supported here,
matching the daemon's UDP listeners. No automatic resume or retransmission.
Failures leave the server copy intact; a fresh download/approval can be used
for another attempt. Server quotas and manual cleanup still apply.
