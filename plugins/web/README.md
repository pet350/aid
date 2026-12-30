# Web search plugin 0.2.0

AID 0.5.1-web-search-dev2 extends the optional `web.so` native ABI 1 module.
It uses an administrator-configured SearXNG instance to retrieve current
public web search snippets and source URLs. Both manual commands and
automatic AI tool calls use the current AID session worker. It adds no
daemon library dependency and creates no resident worker threads. The
plugin uses libcurl, json-c and pthreads already used by AID.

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
