## libaidclient 0.1.1 / text client 0.1.12 (serial transport checkpoint)

- Add plaintext and AID1-encrypted POSIX serial transport, with separate
  options/init/create API preserving the 0.1.0 binary and source ABI.
- Support matching baud, data bits, stop bits and parity, newline-framed
  encrypted replies, bounded writes/reads, cancellation and tty restoration.
- Text client accepts serial flags and resets listener-scoped privilege and
  memory at startup; waits for acknowledged logout on normal privileged exit.
- Existing AID1 credential opt-in still required; restricted LDAP operations,
  extended client memory and TCP downloads are not expanded to serial yet.
- Cover the new API with PTY fault cases and the real AID daemon with a
  virtual null-modem integration test. Daemon/plugin versions unchanged.

## libaidclient 0.1.0 / text client 0.1.11 (client library development checkpoint)

- Extract the existing connected UDP/AID1 and UNIX transport and crypto into
  a toolkit-independent C library with opaque per-connection handles,
  caller-owned replies, bounded requests and cancellation-aware receive.
- Produce a static archive and a versioned shared library. The text client
  links statically by default; no runtime shared-library installation required.
- Preserve the terminal's authentication, extended memory, conversation files
  and verified TCP/TLS download flow. Daemon and plugin versions unchanged.
- Add public API tests for independent concurrent connections, wire compatibility,
  payload limits, malformed replies, timeout, cancellation and UNIX framing.

## 0.5.1-web-search-dev5 (optional file transfer startup hardening)

- Invalid or missing TCP/TLS settings, missing legacy transport opt-in and
  worker startup failures leave the transfer service disabled, not the daemon.
- Log the failed setup stage without exposing private key material; reject
  encrypted PEM keys without an interactive password prompt.
- Show actual TCP/TLS availability in /status; existing /webdownload status
  remains session-specific. Client delivery still requires verified TLS and
  explicit approval; server-side downloads and ordinary requests remain usable.
- Regression tests cover disabled and broken configurations, no TCP listener,
  preserved server-only approval, and clean daemon shutdown.
- Uniform core header banners and DaemonContext organization retained.

## 0.5.1-web-search-dev4 (temporary TCP/TLS client transfer)

- Add daemon-owned bounded file transfer workers and per-listener temporary
  TCP sockets; reuse the originating UDP numeric port.
- Add manual-only optional ABI-1 file offer callback, with previous
  authorization-tail compatibility retained.
- Web 0.4.0 supports /webdownload confirm ID client; server storage stays intact.
- Text client 0.1.10 verifies TLS identity, size and SHA-256 and publishes
  privately without overwrite. Explicit legacy UDP opt-in required.
- Defaults off; existing server-only downloads and UDP clients remain compatible.

## 0.5.1-web-search-dev3 (confirmed server file downloads)

- web.so 0.3.0: opt-in public HTTPS server downloads by selected result
  or explicit URL, /web download preview and privileged /webdownload
  pending/confirm/cancel/list/status. AI webrequest may only propose (opt-in).
- Single-use approvals scoped to session and authorization epoch; default
  local UNIX confirmation, encrypted UDP explicitly gated, never plain UDP.
- Exclusive owner-only partial files, streaming SHA-256, bounded duration,
  file size, storage quota/count and concurrency, no overwrite, no execution.
- Shared Dev2 public HTTPS transfer engine and socket/redirect checks.
- Binary and real TLS fixture coverage, approval/epoch/transport isolation,
  failed download cleanup, quota/concurrency and Gemini proposal tests.
- TCP client file transfer is reserved for Dev4; no ABI or client change.

## 0.5.1-web-search-dev2 (public webpage retrieval checkpoint)

- web.so 0.2.0: optional /web open N [part], /webopen and automatic
  webopen AI tool for session-scoped numbered search results.
- Explicit opt-in; verified public HTTPS port 443 only; address validation
  at actual socket creation, checked redirects, no proxies or authentication.
- Bounded download, deadline, text extraction and UTF-8 page sections
  without retaining downloaded pages; shares search concurrency and quota.
- Best-effort HTML/plain text extraction; no browser, script execution,
  PDF or arbitrary URL fetch. No change to plugin ABI or client.
- Local real TLS test fixtures, URL/address and extraction unit tests,
  real UDP manual open and Gemini sequential search/read regression tests.

## 0.5.1-web-search-dev1 (public web search checkpoint)

- web.so 0.1.0 optional native plugin, configured SearXNG JSON search
  endpoint, /web, /business, numbered results, /web sources and /web show N.
- Ordinary manual and structured AI tool search; targeted public business
  name/category and location search, unverified source snippets and URLs.
- No arbitrary webpage fetch, no private-person directory, no external API key.
- Verified TLS by default, explicit private HTTP opt-in, no redirects or
  automatic proxies, 512 KiB body limit, finite timeouts, search budget and
  four concurrent transfers, bounded per-session result selection.
- Standalone build/install/test targets and local HTTP plus real-daemon
  Gemini fixtures. No new ABI, daemon dependency or text-client change.

## 0.5.1-ldap-write-dev2 (LDAP administration completion checkpoint)

- ldap.so 0.4.0: independently opt-in single-entry delete and same-parent
  rename, with the existing scoped, delegated record writer and confirmations.
- Separate, default-off schema additions for AD/Samba AD and OpenLDAP:
  custom string/integer/boolean attributes and auxiliary classes, owned
  OID/name prefixes, distinct credentials, server schema-base validation,
  explicit preview, audit and one-time approval.
- AI, UDP and serial writes remain prohibited; memory and client 0.1.9 unchanged.
- Real libldap TLS fixture coverage for new write BER, scope, credential
  separation, denied schema base and consumed confirmations.

## 0.5.1-ldap-write-dev1 (memory + LDAP administration integration)

- Carry the confirmed LDAP add/modify prototype forward onto the tested memory
  checkpoint, retaining text client 0.1.9 and all memory/session lifecycle limits.
- Keep record writes opt-in, local UNIX only, scoped and separately authenticated.
  No AI, UDP, delete, rename, or schema writes in this checkpoint.
- ldap.so 0.3.1: report config error line and known option without values;
  distinguish permission/file errors from malformed settings. Wipe pending
  operation storage at orderly plugin shutdown.

## 0.5.1-ldap-admin-dev1 (development checkpoint)

- ldap.so 0.3.0: manual local UNIX-only /ldap_write add and modify
  (selected metadata replacement), default disabled; separate delegated
  write bind and strictly scoped write DN subtree in either LDAP mode.
- Bounded, mutex-protected pending operations, exact previews, random
  one-time 120-second tokens tied to session and authorization generation,
  cancellation and no retries after confirmation. Audit session, operation,
  DN, field count and result without attribute values or tokens.
- ABI 1 optional AIDPluginIO authorization-generation tail; old binaries
  remain compatible with the new daemon. Check queued authorization epoch
  for privileged manual plugin dispatch as well as restricted AI reads.
- AI writes, UDP/serial writes, account-control/membership changes, deletion,
  rename and schema writes remain unavailable; no confirmation bypass.
- New real libldap TLS fixture tests and existing daemon read regressions.

## Text client 0.1.9 (interactive conversation restore)

- Add /memory restore UUID or TITLE and /memory load aliases, without
  reconnecting. Authenticate and lock the destination before saving and
  switching away from the current conversation; preserve current memory on
  errors. Avoid creating an empty untitled file on the first switch.
- List explicit save/load/restore commands in /help, /memory --help and
  startup --help. Exact title lookup is bounded and rejects ambiguity.
- Keep AES-GCM v3 files, UUIDs, password handling and daemon protocol
  unchanged. Add live encrypted UDP switching and rejection regressions.

## 0.5.1-memory-dev4 (session lifecycle and final memory checkpoint)

- Configurable monotonic UDP idle expiry (default 1800 seconds; 0 disables),
  startup config/CLI/env and privileged /sessions timeout. Keep busy, queued
  and LDAP-pending sessions intact; reset privilege and discard RAM
  conversation state on expiry. Report expirations in /stats.
- Reap stopped workers promptly in the existing I/O loop, release stream
  buffers after joining, and fix UNIX EOF while a worker is already idle.
  Preserve half-close response delivery and validate poll session identity
  when a descriptor or slot is reused. No new daemon threads or wire changes.
- Add 64-worker EOF, real UDP/UNIX lifecycle, and 320-turn saturation
  regressions alongside the existing encrypted client/persistence tests.
- Text client remains 0.1.8; UUID files, saved titles and AES-GCM format
  are unchanged.

## Text client 0.1.8 (memory-dev3 directory diagnostics)

- Explain rejected memory directory permissions, ownership, links, missing
  parents, lock conflicts and invalid conversation selections. Preserve
  owner-only storage; do not silently chmod existing directories.
- Test automatic subdirectory creation, normal mkdir permissions, nested
  paths, and rejection of symbolic links including trailing slashes.

## 0.5.1-memory-dev3 (encrypted persistent conversations)

- Text client 0.1.7: AES-256-GCM authenticated persistence using existing
  OpenSSL; fresh salt and nonce for every save, PBKDF2-HMAC-SHA256 with
  600,000 iterations, independent hidden memory passphrase or
  AID_MEMORY_KEY. Verify authentication before parsing, no plaintext
  temporary files. No changes to UDP wire encryption or daemon limits.
- UUIDv4 conversation identity, encrypted title, private UUID file directory,
  offline listing, /memory uuid, name, list, save and restore. Separate
  per-file advisory lock and atomic owner-only file replacement.
- Explicit migration from trusted v1/v2 plaintext memory; default refusal
  of legacy plaintext and no plaintext saves. Incompatible with older
  clients; back up before migrating.
- Test wrong keys, tampering, permissions, lock contention, legacy migration,
  metadata/UUID mismatch, distinct conversations and persistence regression.

## 0.5.1-memory-dev2 (working conversation memory)

- Add default-off bounded daemon summaries with configurable threshold and
  byte cap, CLI/env/config and privileged EXEC settings. Use the existing
  worker slot, no tools/chunking/retries, commit only successful summaries.
  Exclude privileged turns; preserve normal FIFO fallback on errors.
- Text client 0.1.6: optional automatic or explicit client summaries,
  64 remembered facts with stable IDs, local search/forget/list commands.
  Keep summaries and facts within the existing outgoing context budget.
- Versioned summary protocol independent of AID1, restricted to encrypted
  UDP/local UNIX and user EXEC. Prior memory clients remain compatible.
- Owner-only transcript format 2 persists summaries and facts, and still
  reads/writes raw-only format 1. Clear removes all local layers.
- Regression coverage for policy, failure/cooldown, isolation, old-turn
  compression, persistent facts, malformed files, and protected transport.

## 0.5.1-memory-dev1 (conversation memory development)

- Fix saturated rolling history: evict complete oldest turns before allocating
  a new turn. Configurable turn and byte caps plus global enable/disable;
  retain the existing session_history_max configuration and CLI/env aliases.
- Per-session status and clear, privileged live limits, counts-only debug
  logging; central DaemonContext.memory and session memory structures.
- Separate context from auto-chunking of the current prompt; bound combined
  chunk analysis. Do not save restricted-tool turns or failed AI requests.
- Text client 0.1.5: opt-in extended memory, bounded recent/keyword recall,
  optional owner-only plaintext transcript file, capability negotiation,
  and context replacement rather than recursive history duplication.
- Add offline memory unit and real encrypted UDP mock-provider integration
  tests, including session isolation, source-port changes, persistence and
  unsafe file rejection. Preserve AID1 format, native plugin ABI 1, LDAP
  authentication and read-only LDAP plugin from main.

## 0.5.1-plugin-dev9-fix1 (retry safety checkpoint)

- Address code-scanning alert #8: clamp retry count before calculating
  total attempts; enforce 100 additional attempts at most.
- Shared checked numeric parser for retry count and base delay in config,
  CLI, environment and privileged EXEC. Reject malformed/out-of-range
  values with source-specific messages; reject incomplete CLI options.
- Avoid integer backoff overflow and invalid floating-point sleep casts;
  accept finite nonnegative numeric provider hints, otherwise use fallback,
  and cap each wait at 60 seconds.
- Serialize runtime retry updates with the existing statistics mutex
  protecting worker snapshots. Add mocked retry and real daemon configuration
  and privileged EXEC regressions, including optional integer/float UBSan.
- No LDAP plugin feature or ABI changes.

## 0.5.1-plugin-dev9 (development checkpoint)

- ldap.so 0.2.0: default-off ALLOW_AI_READ=Yes/No in either LDAP
  configuration mode; separate privileged AI-only read callback with
  bounded search, get, tree, RootDSE and schema discovery.
- Preserve ABI 1; restricted tool catalog and dispatch require the plugin
  policy, requested/current privilege generation and permitted transport.
  No plaintext UDP, serial, write verbs or credential/server overrides.
- Exclude restricted-tool turns from rolling conversation history; prevent
  delivery after privilege revocation. Explicitly document disclosure to
  the configured provider and the legacy AID1 transport limit.
- Resolve relative CN/OU/UID DNs below the configured base and install a
  private default ldap.conf without replacing an existing file.
- Add mock Gemini/OpenAI integration coverage against TLS LDAP fixtures
  and real encrypted UDP, along with policy, history and revocation tests.

## 0.5.1-plugin-dev8 (development checkpoint)

- ldap.so 0.1.1: default-off ALLOW_ENCRYPTED_UDP=Yes/No in the private
  plugin configuration, usable in system and independent modes.
- Permit manual privileged read-only LDAP operations on encrypted UDP
  listeners only when opted in; reject plaintext UDP and serial regardless
  of privilege. Preserve local UNIX access and the separate LDAP
  authentication policy. AID1 is legacy CBC without integrity or replay
  protection; warn when enabled. No write operations or AI dispatcher access.
- Preserve ABI 1 layouts: add an opt-in transport flag and optional pure
  policy hook; missing or denying hooks fail closed. Release the listener,
  session and registry mutexes before invoking plugin code.
- Test real encrypted UDP packets, plaintext denial, listener isolation,
  privilege, independent/system configuration, and authentication policy.

## 0.5.1-plugin-dev7 (development checkpoint)

- Add optional ldap.so 0.1.0: privileged local UNIX directory searches,
  selected attributes, one-level tree, RootDSE and AD/OpenLDAP schema discovery.
- USE_SYSTEM_LDAP=Yes inherits the enabled daemon LDAP lookup configuration;
  No uses an owner-only plugin config and independent read-only bind.
  Verified TLS, no referrals/alias dereference, bounded entry/output limits,
  worker-local connections; no AI dispatch or record/schema write APIs.
- Preserve ABI 1 descriptor/IO layouts with an optional host-init symbol
  and local-only manual privileged operation flag. Existing modules need
  no rebuild. Add independent build/install/test targets and TLS fixtures.
- Future checkpoints add staged record and schema writes with explicit,
  session-bound human confirmation, separate write authorization and auditing.

## 0.5.1-plugin-dev6 (development checkpoint)

- Text client 0.1.4: append local color and exit command reference to /help
  in both EXEC modes; /color aliases /colors, with local color help.

- Add optional dns.so 0.1.0: /dns and automatic AI lookups for A, AAAA,
  PTR, MX, NS, CNAME, TXT, SOA, SRV and CAA, with TTLs and DNS status.
- Read the daemon host's configured nameservers or an administrator-defined
  AID_DNS_SERVER numeric override. No arbitrary client-selected resolvers,
  zone transfers, updates, shell commands or new runtime dependencies.
- Use bounded connected UDP plus TCP fallback, transaction/question
  matching, a shared six-second deadline, terminal-safe record decoding
  and worker-local context; no additional threads or global DNS state.
- Add plugin-dns, install-dns-plugin and test-dns targets, including
  loopback UDP/TCP, malformed replies, reverse DNS, concurrency, timeout
  and real daemon manual/automatic dispatch tests. Preserve ABI 1.

## 0.5.1-plugin-dev5 (development checkpoint)

- Recipes.so 0.3.0: numbered online search results and /recipes show
  <number|UUID>; TheMealDB ingredient/direction retrieval and bounded
  Wikibooks extract or source markup, with original links retained.
- Add read-only recipeshow AI tool; no changes to plugin ABI or core dispatch.
- Add opt-in persistent shared UUIDv4 bookmarks via AID_RECIPES_BOOKMARK_FILE.
  Privileged manual bookmark/unbookmark; normal users may list and view.
  Atomic private JSON writes, deduplication and bounded storage; no API keys
  or complete offline recipe copies are stored.
- Limit search result state to 64 sessions, ten results per session, 30-minute
  expiration; no extra worker threads. Protect mutable state with a mutex
  and keep network calls outside it.
- Test source retrieval, session isolation, restart persistence, permission
  enforcement, deduplication, and sequential Gemini tool calls.

## 0.5.1-plugin-dev4 (development checkpoint)

- Recipes.so 0.2.0 adds opt-in online search via official TheMealDB V1
  and Wikibooks Cookbook APIs; /recipes online and /recipeweb search by
  keywords or dish name, and /recipes sources shows source status.
- Return source titles and links, with at most five results per provider.
  Preserve the offline library, existing serving/metric conversion and ABI 1.
- Source settings are startup snapshots. HTTPS-only fixed endpoints, bounded
  transfers, no redirects or retries, and partial failure reporting run on
  existing session workers; diagnostics omit API keys and query text.
- Add deterministic loopback API and Gemini tool-dispatch tests. Broader
  web search and full remote recipe retrieval remain future work.

## 0.5.1-plugin-dev3 (development checkpoint)

- Add optional recipes.so 0.1.0: /recipes search and /recipe detail,
  both available as direct commands and automatic AI tools.
- Provide eight original offline recipes with serving-size scaling and
  approximate US-to-metric volume/mass conversions.
- Support administrator-selected, bounded, immutable JSON library via
  AID_RECIPES_FILE; validate schema, file ownership/permissions and unique IDs.
- Add dedicated build/install/test targets and editable example JSON.
  No additional native dependencies, extra worker or plugin ABI change.

## 0.5.1-plugin-dev2 (development checkpoint)

- Keep LDAP and native plugins enabled by default at build time, with
  independent WITH_LDAP=0 / WITH_PLUGINS=0 overrides. Track these options,
  PREFIX and PLUGIN_DIR so switching variants automatically rebuilds;
  add make build-options to display the effective settings.

- Add optional calculator.so 0.1.0: /calc and /convert, available to both
  user commands and automatic AI tools.
- Local scientific expressions, real-valued long double arithmetic, powers,
  trigonometry, logarithms, factorial, combinatorics and unit conversions.
- Bound input size, recursion, iteration work and response size; validate
  domains, syntax and unit dimensions; use request-local state and locale.
- No network/API key, shell, extra worker or ABI change. Add build, install
  and regression test targets; retain maps, weather and LDAP support.

## 0.5.1-plugin-dev1 (development checkpoint)

- Add optional maps.so 0.1.0, with native /maps and automatic AI tool dispatch.
- Use current HeiGIT Photon geocoding and OpenRouteService routing endpoints;
  support driving, walking and cycling, coordinates and public place names.
- Return resolved locations, distance, duration and bounded direction overview;
  report ambiguous matches, missing configuration, upstream errors and limits.
- Separate HTTP, request parsing and route-data modules; use immutable settings
  and request-local data on the existing session worker.
- Add dedicated build/install/test targets and provider key setup documentation.
- Preserve existing ABI and daemon behavior; mock-test route calls end-to-end.
- Derive listener test version expectations from VERSION instead of 0.4.9.

## 0.5.0 — LDAP and pluggable tools milestone

- Promote the verified Samba AD LDAP authentication checkpoint to 0.5.0.
- Preserve optional LDAP builds/runtime, the dedicated authentication worker,
  verified TLS, direct group membership checks and opt-in legacy UDP auth.
- Retain the native plugin ABI, weather plugin, Gemini and OpenAI-compatible
  tool dispatch, and standalone text client 0.1.3.
- No functional changes from the final LDAP development checkpoint.
- Live Samba AD authorization verified by the maintainer. Native-client UDP
  authentication regression tested against AID and a TLS directory fixture.
  Live native-client UNIX socket and OpenAI-compatible provider validation
  remain follow-up tests; nested LDAP membership and authenticated AID wire
  transport are future work.

## 0.4.9-ldap-dev2 (development checkpoint)

- Include standalone text client 0.1.3 under clients/aid-text-client, built
  and versioned separately. Add configurable colors, prompt-aware auth,
  UNIX socket transport and client tests without GTK/GLib dependencies.
- Document unquoted LDAP group config values, local UNIX administration and
  the optional legacy UDP credential-transport setting.

- Initialize configured/active log levels after config, CLI and environment
  parsing: debug=true selects DEBUG, otherwise INFO.
- Report LDAP operational failures at WARN with stage, fixed libldap error
  descriptions and numeric status; name any failed connection option.
- Preserve verified TLS, authentication decisions and credential redaction.
- Add regression checks for debug startup/default restore and error logging.

## 0.4.9-ldap-dev1 (development checkpoint)

- Integrate optional LDAP enable authentication with a dedicated idle worker
  owned by DaemonContext; runtime remains disabled by default.
- Support LDAPS and mandatory StartTLS, verified CA, lookup bind, unique user
  and group search, direct DN membership, separate user credential bind.
- Add per-session authentication stages and explicit credential frames,
  cancellation, bounded single-job admission, secret-free logging and
  fail-closed privilege transitions. Local password is not a fallback.
- Default authentication transport to UNIX; legacy encrypted transport is
  opt-in for independently protected networks. Plain UDP is refused.
- Add WITH_LDAP=0 for minimal builds and test-ldap with TLS protocol fixture.
- Provide prompt-aware local admin console. Live directory integration and
  remote text-client support remain release validation tasks.

## 0.4.9-plugin-dev4 (development checkpoint)

- Add OpenAI-compatible Chat Completions automatic tool adapter, using the
  same validated registry, session worker and admission control as Gemini.
- Replay assistant tool calls and matching tool_call_id responses; reject
  duplicate IDs and malformed or oversized batches before executing tools.
- Keep four-call budget, opt-in configuration, nonprivileged tools and
  runtime disable checks; require a tool-capable model/endpoint.
- Bound OpenAI-compatible HTTP requests and responses to 1 MiB, reject
  partial transfers, and exclude intermediate tool turns from session history.
- Add offline Chat Completions regression tests alongside Gemini tests.
  No new build dependencies or plugin ABI changes; reuse weather 0.2.0.
- Live OpenAI-compatible deployment and LDAP authentication remain pending.

## 0.4.9-plugin-dev3a (maintenance checkpoint)

- Group the session and listener arrays, counters, and registry locks into
  AidSessionRegistry and AidListenerRegistry within DaemonContext.
- Move worker admission accounting, mutex and condition into AidFlowControl.
  Preserve the existing worker model, limits and recursive listener mutex.
- Remove unused root log_mutex; keep the existing process-wide logging lock.
- Add regression coverage for a shared single-worker budget and runtime
  UDP listener add/stop/reset. Plugin ABI, configuration and wire formats
  are unchanged. LDAP and additional provider tool calling remain pending.

## 0.4.9-plugin-dev3 (development checkpoint)

- Test harness compatibility with Python 3.6: standard-library threaded HTTP
  fallback, portable subprocess options and configurable PYTHON in Makefile.

- Add provider-independent, validated AI tool registry and Gemini
  generateContent function calling with ordered responses, preserved model
  metadata and per-conversation call budget.
- Automatic calls are opt-in, never privileged and recheck plugin enable
  state at dispatch. Keep ABI 1 layout and existing manual commands.
- Weather 0.2.0 adds structured JSON arguments; upgrade daemon and module
  together. No new core dependencies.
- Bound Gemini request and response bodies to 1 MiB; retain only final
  assistant text in session history, excluding model thought parts.
- Add mock provider/HTTP and UDP integration tests for automatic tools.
- OpenAI-compatible tool calling and official LDAP release remain pending.

## 0.4.9-plugin-dev2 (development checkpoint)

- Weather plugin 0.1.1: restore compatibility with json-c 0.13 headers,
  retain trailing-data checking and reject undefined symbols when linking.

- Add optional weather.so 0.1.0 using ABI 1, Open-Meteo and existing libraries.
- Register /weather with automatic help, city/region, ZIP and coordinate
  lookup, configurable units and 1-7 day forecasts.
- Bound HTTP time, JSON depth, response bodies and output; handle ambiguity,
  missing fields and upstream errors. No API key for non-commercial free
  service use and no AI provider calls.
- Add independent weather build/install/test targets and mock HTTP tests,
  including actual daemon UDP dispatch.
- Keep core dependency set and ABI unchanged. AI automatic tool dispatch
  and LDAP authentication remain future work.

## 0.4.9-plugin-dev1 (development checkpoint)

- Add optional native plugin registry and versioned ABI SDK.
- Add startup .so scan, trusted-directory validation, dynamic help,
  privileged runtime enable/disable and session-worker dispatch.
- Supply independent example module and local integration tests.
- Fix UTF-8 auto-chunk nonprogress, cap pathological chunk counts and add regression.
- Rename remaining single-letter config and getopt identifiers without touching literals;
  correct three malformed numeric format strings.
- Add plugin configuration, CLI and environment controls. Preserve existing listener
  settings, AID1 protocol and logging checkpoint.
- LDAP and AI tool calling are still pending. See README-PLUGINS.md for test limitations.

# AID Changelog

## 0.4.6
- Added privileged runtime listener management: add UDP, UNIX socket, and serial listeners; stop or reset a named listener.
- Added listener lifecycle locking to coordinate runtime changes with the I/O poll loop and response writes.
- Expanded `help.c` with all listener command syntax, privilege requirements, and runtime persistence notes.
- Added integration coverage for runtime UDP, UNIX socket, and serial listener add/stop/reset behavior.
- Updated the README with runtime listener examples and endpoint validation behavior.

## 0.4.5
- Split interactive command help into `help.c` and `help.h`.
- Added multi-listener configuration quick-start instructions.

## 0.4.4
- Added named, simultaneous UDP, UNIX-domain socket, and serial listeners within one daemon process.
- Added listener-specific endpoints, enable/disable state, stream terminators, and encryption policy.
- Kept AID1 AES-256-CBC/PBKDF2 transport framing compatible with existing encrypted UDP clients.
- Added a default limit of eight simultaneous AI-provider calls across up to 32 client sessions.
- Added configurable listener, session, queued-request, and provider-call limits.
- Added controlled queue-full responses and listener status commands (`/listeners`, `/listener status`).
- Made `/help` show the Cisco-style command reference and current privilege; preserved `on`, `off`, and `status` command behavior.
- Added named-listener configuration sections, CLI listener overrides, and per-listener environment overrides.
- Allowed healthy listeners to continue if another listener fails to bind.
- Added safe UNIX socket path handling and mode `0660` for created sockets.
- Fixed shutdown joining of session threads more than once and moved mutex operations out of the signal handler.

## 0.4.3
- Added Cisco-style user and privileged EXEC modes with PBKDF2-SHA256 enable-password verification.
- Added the `aid-keygen --enable-password` helper.
- Added session-scoped privilege state and command authorization.

Earlier changes are documented in the release source history.

## 0.4.7 maintenance update (2026-10-29)
- Corrected `AID_VERSION` to 0.4.7; existing `main.h` declaration remains the single exported version symbol.
- Released `listeners_mutex` during the blocking `poll()` in the I/O service loop, then reacquired it before processing events. This prevents the poll timeout from delaying worker responses. Requires runtime regression testing for listener changes and shutdown races.
- Reworked `ai_retry.c` into readable C formatting with descriptive local and parameter names, preserving its existing retry behavior.
- Renamed abbreviated configuration key/value locals in the config parsing section.
- Built successfully with `make`; live transport/concurrency regression testing remains outstanding.
