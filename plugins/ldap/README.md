# LDAP administration plugin 0.2.0

AID 0.5.1-plugin-dev7 introduced a native, optional, **read-only** directory
administration module for Samba AD / Active Directory and OpenLDAP.
It is separate from the existing [LDAP authentication worker](../../README-LDAP.md).
There are no additional resident worker threads. Manual commands never
call the AI provider. Dev9 adds optional, default-off AI read tools.
The module binds on demand on the current session worker and releases the
connection when the request ends. Dev8 adds an explicit, default-off opt-in
for read-only administrative commands over legacy encrypted UDP.

## Build and install

Use the OpenLDAP development package (openldap2-devel on SUSE; libldap2-dev
or libldap-dev on Debian-based distributions) already needed for AID's
LDAP authentication. The module links libldap, liblber and json-c
(already a daemon dependency).

    make -j$(nproc) PREFIX=/usr
    make PREFIX=/usr plugin-ldap
    make PREFIX=/usr PYTHON=python3.11 test-ldap-plugin

The daemon binary must also be upgraded for the optional host configuration
hook and transport policy flag. Existing ABI 1 plugins need no changes.
Stop the daemon before replacing a loaded shared library. Use the same
PREFIX and PLUGIN_DIR as the installed service:

    systemctl stop aid
    make PREFIX=/usr install
    make PREFIX=/usr install-ldap-plugin
    systemctl start aid

Back up any locally customized service file/configuration before installing.
The general install target does not install ldap.so; installation is explicit.
The separate `plugin-ldap` target can build even with WITH_LDAP=0 when the
development libraries are available, and independent mode works without
compiled-in daemon LDAP authentication. The aggregate `plugins` target skips
ldap.so when WITH_LDAP=0 to avoid requiring these libraries for embedded builds.

## Configuration

The default is `USE_SYSTEM_LDAP=Yes`. If the daemon's [ldap] section is
enabled and working, no additional configuration file or password is
necessary. At initialization the plugin copies only its required connection
settings (server URI, base DN, read-only lookup DN/password, CA, timeout and
user search scope) from the daemon. It does **not** share a connection with
the authentication worker. It does not inherit the user/group OU restrictions:
search is based at the configured base DN, so directory ACLs are essential.

If the daemon's LDAP subsystem is disabled or unavailable, the plugin will
not initialize in system mode. It never silently switches servers or binds
anonymously.

The install-ldap-plugin target installs the example under
`/usr/share/aid/ldap-plugin.conf.example` and creates
`/etc/aid/plugins/ldap.conf` with mode 0600 if absent. It never overwrites
an existing config. The default path can be staged via DESTDIR and SYSCONFDIR.
Edit the existing private config for customization.

Both system and independent mode support max_search_results (1–100),
ALLOW_ENCRYPTED_UDP and ALLOW_AI_READ (both Yes/No, default No).

    USE_SYSTEM_LDAP=Yes
    ALLOW_ENCRYPTED_UDP=No
    ALLOW_AI_READ=No
    max_search_results=25

For a separate directory, explicitly select independent mode:

    USE_SYSTEM_LDAP=No
    ALLOW_ENCRYPTED_UDP=No
    ALLOW_AI_READ=No
    server_uri=ldap://directory.example.org:389/
    base_dn=DC=example,DC=org
    lookup_bind_dn=CN=aid-lookup,OU=Services,DC=example,DC=org
    ca_file=/etc/aid/directory-ca.pem
    timeout_seconds=5
    search_scope=sub
    max_search_results=25

Supply its read-only bind password through a root-only systemd EnvironmentFile
with AID_LDAP_PLUGIN_PASSWORD or through lookup_password in the private config.
The environment value wins in independent mode. Do not use the daemon's
authentication password variable for the independent plugin. Do not put
credentials on the command line or in Git. File values are literal after
trimming outer whitespace; do not quote DNs or names. Use the environment
for passwords containing leading/trailing whitespace.

The config path can be overridden using an absolute AID_LDAP_PLUGIN_CONFIG
environment value. Files must be regular, non-symlink, daemon/root-owned,
mode 0600/0400 (no group or world access), and no larger than 16 KiB;
keep parent directories trusted. Invalid, duplicate or unknown keys
reject the plugin. System mode rejects independent credentials or server
options. Configuration changes require a restart.

`ldap://` always negotiates StartTLS, and `ldaps://` always uses TLS.
Certificate verification is mandatory (configured CA or system trust).
Referrals and alias dereferencing are disabled. No plaintext fallback,
anonymous bind, arbitrary per-request server override or password prompts
are allowed. Use delegated, read-only directory ACLs, not a domain administrator
or schema administrator as the lookup bind account.

The timeout is per LDAP operation (1–15 seconds), not an aggregate request
deadline. Searches limit returned entry count, and responses are capped by
AID's 8 KiB plugin output buffer. libldap may still allocate a large server
response (for example, a large schema or group); query a trusted directory
and narrow filters. No LDAP bind password or raw directory diagnostic is
printed by the plugin. Directory values use escaped control/non-ASCII
bytes to protect terminal display.

## Commands

For directory administration, SSH to Jakku and use the native text
client on its local UNIX socket:

    aid-text-client --socket /run/aid/aid.sock --timeout 60

    AID> /enable
    Username: ...
    Password:
    AID# /plugins info ldap
    AID# /ldap --help
    AID# /ldap status
    AID# /ldap rootdse
    AID# /ldap search (sAMAccountName=pete)
    AID# /ldap tree
    AID# /ldap tree OU=GigaWeston,DC=gigaware,DC=lan
    AID# /ldap tree OU=Users,OU=GigaWeston
    AID# /ldap get CN=pete,OU=Users,OU=GigaWeston,DC=gigaware,DC=lan
    AID# /ldap schema
    AID# /ldap schema sAMAccountName

Use actual DNs from your directory. The status command is local config
information, not a health probe; rootdse is the first network probe.
Search accepts a complete LDAP filter and returns matching DNs, using
the inherited user scope or independently configured search_scope.
Tree lists one level of children; get uses base-object scope and returns
a curated attribute list (names, object classes, membership and common
contact fields), not all attributes or password material. Tree/get DNs
can be full DNs with the configured base suffix or relative CN/OU/UID DNs,
which are resolved below the configured base. Full out-of-base DNs with DC
components are rejected. Parsed attribute names are compared case-insensitively,
but suffix values must match exactly. Use the configured base DN spelling. Directory ACLs are the actual data-access boundary, not
the suffix check.

Schema discovery reads RootDSE, then uses the advertised schemaNamingContext
for AD-compatible directories or subschemaSubentry for OpenLDAP-like servers.
Supply an LDAP display name for an exact AD class/attribute query or a
case-insensitive substring match against OpenLDAP schema definitions.
Names are limited to 128 letters/digits/dot/hyphen/underscore. Large output
is truncated with a clear indication; use a specific schema name. All
operations return directory data, not synthesized AI answers.

## Optional encrypted UDP access

The plugin is privileged, including its optional AI read operation. It is available on trusted local
UNIX sockets by default. **Plaintext UDP and all serial transports are
always denied**, including privileged sessions. To allow read-only LDAP
commands from an encrypted UDP listener, edit the existing private
/etc/aid/plugins/ldap.conf (do not overwrite independent-mode settings):

    ALLOW_ENCRYPTED_UDP=Yes

Restart AID. This setting is independent of USE_SYSTEM_LDAP and the
daemon's [ldap] authentication policy. With LDAP-based /enable authentication,
the daemon's [ldap] section must also explicitly permit legacy encrypted
authentication:

    allow_legacy_encrypted=true

Use the encrypted listener (5556 in the Jakku example), with the shared
transport key configured in the client, and opt in to legacy LDAP credential
transport using the native client:

    aid-text-client --host jakku.gigaware.lan --port 5556 --timeout 60 --encrypt --allow-legacy-ldap

After /enable and successful authentication, /ldap status reports the
plugin's encrypted UDP setting. Use the commands above as usual. The
daemon checks the actual listener and plugin policy, not just the port
number. The other UDP listener remains usable for ordinary plaintext chat
but cannot invoke the LDAP plugin. Setting ALLOW_ENCRYPTED_UDP=No again
and restarting restores local-only access.

**Security limitation:** OpenSSL AES-256-CBC in the AID1 wire format
provides encryption but no cryptographic packet authentication or replay
protection. The legacy opt-in is intended only for an independently
protected, trusted network, e.g. a secured VPN. Do not expose it directly
to the Internet; prefer UNIX over SSH for real credentials. All future
record/schema mutation commands require a separate security design and
must not inherit this legacy UDP exception. Keep directory TLS verification
and restrictive read-only lookup ACLs in both configuration modes.

## Optional AI read access (dev9)

Keep ALLOW_AI_READ=No to restrict LDAP to manual /ldap commands. To allow
automatic directory queries, edit the private LDAP plugin config:

    ALLOW_AI_READ=Yes

Also set ai_tools_enabled=true in the global section of aid.conf, restart AID,
and authenticate with /enable. For encrypted UDP the separate opt-in described
above is still required. /ldap status reports both plugin settings. The model
does not acquire privileged access just because it asks for LDAP. User EXEC,
plaintext UDP and serial cannot advertise or dispatch LDAP AI tools.

Example requests after successful /enable:

    List users in OU=Users,OU=GigaWeston.
    Look up the record for sAMAccountName pete.
    Show the schema definition for sAMAccountName.

The dedicated ldap_read operation permits only search, get, tree, schema and
rootdse. The model can specify a bounded search filter and optional search
base within the configured directory; get uses a curated attribute list.
No server/credential overrides, arbitrary attribute selection, add, modify,
delete, rename, LDIF import or schema modification exist. Access is limited
by the same entry/output bounds and read-only bind ACLs as manual commands,
plus the daemon's four-call tool budget.

**Disclosure:** enabling this setting allows actual directory results to be
sent to the configured AI provider. Review its data handling and your LDAP
ACLs first. Read-only does not mean confidentiality. All turns advertising
restricted read tools are excluded from AID rolling conversation history,
even if the model makes no LDAP call. Privilege is checked at enqueue,
catalog, dispatch and final delivery; /disable invalidates pending restricted
responses even after re-enable. Disabling the plugin denies further calls.
Neither mechanism can retrieve data already sent to the provider or shown
to a client; client/provider-side storage is outside the daemon's control.
Manual LDAP results are not sent to the provider. Avoid pasting confidential
directory output into ordinary chat.

The same rules apply to Gemini and supported OpenAI-compatible providers.
Set ALLOW_AI_READ=No and restart to return to manual-only operation.

## Verification and future roadmap

`make test-ldap-plugin` uses libldap and disposable loopback TLS directory
fixtures, plus the real daemon for privilege/transport checks when native
plugins are compiled in. Tests cover both config modes, verified StartTLS and
LDAPS, CA refusal, failed binds, bounded output, schema discovery, concurrent
worker-local calls, no write operations, and secret-free diagnostics.
Encrypted UDP tests use real AID1 packets and verify default denial, opt-in,
plaintext rejection, listener separation, privilege, no auth-policy bypass,
and denial of write verbs.
The UNIX end-to-end test is skipped only when AF_UNIX is unavailable or
explicitly disabled for the testing environment. Test actual Samba/OpenLDAP
schemas and delegated ACLs on a development directory before production use.

Dev9 adds mock-provider end-to-end tests with real LDAP TLS and encrypted UDP,
including default denial, transport restrictions, invalid read actions,
revocation, queued privilege and history exclusion.

0.2.0 contains no record or schema write API. Later releases
will introduce staged add/modify/delete/rename and LDIF import, then schema
administration. A pending change must be reviewed and explicitly confirmed
by the human in the same authorized session; automatic AI calls will never
confirm changes. Write credentials, authorization, expiry and audit will be
implemented and tested before write support is enabled.
