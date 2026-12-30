# LDAP administration plugin 0.4.0

AID 0.5.1-plugin-dev7 introduced a native, optional, **read-only** directory
administration module for Samba AD / Active Directory and OpenLDAP.
It is separate from the existing [LDAP authentication worker](../../README-LDAP.md).
There are no additional resident worker threads. Manual commands never
call the AI provider. Dev9 adds optional, default-off AI read tools.
The module binds on demand on the current session worker and releases the
connection when the request ends. Dev8 adds an explicit, default-off opt-in
for read-only administrative commands over legacy encrypted UDP.
0.4.0 adds opt-in single-entry deletion, same-parent rename, and separately
gated custom schema additions to the manual-only `/ldap_write` operation.

## Build and install

Use the OpenLDAP development package (openldap2-devel on SUSE; libldap2-dev
or libldap-dev on Debian-based distributions) already needed for AID's
LDAP authentication. The module links libldap, liblber, json-c, OpenSSL
libcrypto and pthreads (already daemon dependencies).

    make -j$(nproc) PREFIX=/usr
    make PREFIX=/usr plugin-ldap
    make PREFIX=/usr PYTHON=python3.11 test-ldap-plugin

The daemon binary must also be upgraded for the optional host configuration
hook, transport policy flag and optional authorization-generation IO tail.
Existing compiled ABI 1 plugins need no changes; update daemon and LDAP
plugin together for write support.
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
to the Internet; prefer UNIX over SSH for real credentials. Record/schema mutation commands are local UNIX only; they do not inherit
this legacy UDP exception. Keep directory TLS verification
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
delete, rename, LDIF import or schema modification are exposed to AI. Access is limited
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
worker-local reads and secret-free diagnostics.
Encrypted UDP tests use real AID1 packets and verify default denial, opt-in,
plaintext rejection, listener separation, privilege, no auth-policy bypass,
and denial of write verbs.
The UNIX end-to-end test is skipped only when AF_UNIX is unavailable or
explicitly disabled for the testing environment. Test actual Samba/OpenLDAP
schemas and delegated ACLs on a development directory before production use.

Dev9 adds mock-provider end-to-end tests with real LDAP TLS and encrypted UDP,
including default denial, transport restrictions, invalid read actions,
revocation, queued privilege and history exclusion.

## Confirmed record administration (0.4.x)

Use a **development directory or dedicated sandbox OU**, not production
accounts. The write account is separate from the lookup/authentication
account, and must have directory-side ACLs granting only the intended
rights inside that OU. The plugin's DN and attribute checks are defense
in depth, not a substitute for delegated directory permissions.

In the existing owner-only `/etc/aid/plugins/ldap.conf` (both modes):

    ALLOW_WRITE=Yes
    ALLOW_DELETE=No
    ALLOW_RENAME=No
    ALLOW_AI_WRITE=No
    ALLOW_SCHEMA_WRITE=No
    REQUIRE_WRITE_CONFIRMATION=Yes
    write_base_dn=OU=AID-Sandbox,DC=example,DC=org
    write_bind_dn=CN=aid-writer,OU=Services,DC=example,DC=org

Create that OU and account first using the directory's supported admin
tools, delegate only create-child and selected property write rights,
and supply the write account password in a protected service
EnvironmentFile as `AID_LDAP_WRITE_PASSWORD` (or `write_password` in the
private plugin config). Password values are never echoed. Do not grant
Domain Admin, Schema Admin, unrestricted write or password-reset rights.
Use unquoted, full DNs with suffix values matching the configured base.
The write base must be a strict descendant of the read base; the
write base itself and DNs outside it are not writable. When enabled,
missing/invalid write configuration rejects the plugin at startup.
Restart after changing the config. Existing configs default to no writes.

The new daemon and module must both be installed. Connect on Jakku:

    aid-text-client --socket /run/aid/aid.sock

Or use `python3 tools/aid-ldap-console.py --socket /run/aid/aid.sock`.
Authenticate normally with /enable. Then type:

    /ldap_write status
    /ldap_write add OU=Test,OU=AID-Sandbox,DC=example,DC=org | objectClass=organizationalUnit | ou=Test

AID returns an exact DN/attribute preview and a random 32-hex-character
token. No directory connection or mutation occurs while staging.
Review the preview and type the returned command, replacing TOKEN
with that token:

    /ldap_write confirm TOKEN

Or `/ldap_write cancel` to discard the pending change. A confirmation
is bound to the current session and authorization generation, expires after
120 seconds (monotonic clock), and is consumed before any network operation,
even on an LDAP error. A new successful preview replaces the previous one for
that session. Expired slots are cleared on subsequent staging/confirmation
calls. Maximum 32 pending writes; no new threads. The mutex protects only
pending state and is released before network I/O. Logout/re-authentication
invalidates old tokens; a daemon restart discards all approvals.

    /ldap_write modify OU=Test,OU=AID-Sandbox,DC=example,DC=org | description=Created by AID
    /ldap_write confirm TOKEN
    /ldap get OU=Test,OU=AID-Sandbox,DC=example,DC=org

Modify replaces each specified attribute's **entire value set**, so review
the operation and existing record first. This is not an atomic compare-and-
swap against current values or a full old/new diff. The server enforces
schema and ACLs. A write with an uncertain result is not retried; verify the
directory before preparing another write. Do not paste secrets as metadata.

Syntax is a single printable ASCII line, with vertical bars separating
fields, no quoted/escaped delimiter or LDIF parsing. Max 4096 input bytes,
12 fields, 512 bytes per value and a 2048-byte full DN. Add permits
objectClass (repeat for multiple classes), cn, ou, uid, and selected
metadata: description, displayName, givenName, sn, title, telephoneNumber,
department, mail. Allowed object classes: top, organizationalUnit,
organizationalRole, person, organizationalPerson, inetOrgPerson, contact
(directory schema dependent). Modify permits only the listed metadata,
one replacement value per attribute. Empty values, password changes,
account control, membership, ACL changes and arbitrary LDIF import are not supported.
Schema additions are separately configured below.

Writes are **never** accepted over either UDP listener, serial, or through
AI tools. ALLOW_ENCRYPTED_UDP continues to apply to reads only. The settings
ALLOW_AI_WRITE=Yes and REQUIRE_WRITE_CONFIRMATION=No
are rejected, not silently ignored. AID1 lacks packet authentication/replay
protection, so writes remain local UNIX-only until a stronger transport
is available. Protect access to the local socket and privileged login.

Audit events tagged [LDAP-WRITE] in daemon stderr/journal include session ID,
operation, target DN, field count and LDAP status; never include passwords,
tokens or attribute values. Treat the log as directory-sensitive data.
These operational logs are not a tamper-proof security audit, nor do they
record the directory username directly. Correlate with daemon session/auth
logs and the LDAP server's own audit records:

    journalctl -u aid --no-pager | grep '\[LDAP-WRITE\]'

`make test-ldap-write` covers TLS bind separation, exact LDAP ADD/MODIFY
requests, rename/delete and generated AD/OpenLDAP schema additions, default-off policy, scope and attribute validation, explicit
confirmation, cross-session/epoch denial, expiry, replay, cancellation,
queue/output bounds, concurrent confirmation and server refusal using
disposable fixtures. `make test-ldap-plugin` includes those tests and
real-daemon transport/AI read regressions (local socket end-to-end where
AF_UNIX is available). Test against a real sandbox OU before production.

Configuration parsing now reports the physical line number and known option name
for malformed, duplicate, out-of-range or unsupported settings. It does not log
values or unknown option names, which could contain secrets. Owner/permission
and file-read errors are reported separately.


## Optional record deletion and rename

Set `ALLOW_DELETE=Yes` and/or `ALLOW_RENAME=Yes` alongside
`ALLOW_WRITE=Yes`, after delegating only the needed rights on the sandbox OU.
Restart. Use the same explicit confirmation procedure for each action:

    /ldap_write rename OU=Test,OU=AID-Sandbox,DC=example,DC=org | OU=Renamed
    /ldap_write confirm TOKEN
    /ldap_write delete OU=Renamed,OU=AID-Sandbox,DC=example,DC=org
    /ldap_write confirm TOKEN

Rename accepts one RDN of the same type (CN, OU or UID), does not move
an entry to a different parent, and asks the server to delete the old RDN
value. Descendants may follow renamed parents. Delete sends a single
LDAP delete with no subtree-delete control; the server handles non-leaf
entries and ACLs. CN=Schema, CN=Configuration, CN=config and CN=Subschema
paths are additionally excluded from ordinary writes. Neither operation automatically rolls back. The preview
identifies the target and operation, not an atomic assertion
about its current identity or contents: inspect the entry first.

## Optional additive schema administration

Schema changes are fundamentally different from record edits. **Use an
isolated test directory**, your organization's allocated numeric OID arc,
a unique name prefix, and a separately authorized schema bind account.
AD/Samba AD schema additions are forest-wide and cannot be deleted.
OpenLDAP uses its writable cn=config tree. Do not grant these rights to
the existing lookup or record writer account.

Edit the existing settings (no duplicate options), using a real allocated
OID arc in place of the placeholder:

    ALLOW_SCHEMA_WRITE=Yes
    schema_format=ad
    schema_base_dn=CN=Schema,CN=Configuration,DC=example,DC=org
    schema_bind_dn=CN=aid-schema-writer,OU=Services,DC=example,DC=org
    schema_oid_prefix=YOUR_ALLOCATED_NUMERIC_OID_ARC
    schema_name_prefix=aid

Supply the password with AID_LDAP_SCHEMA_PASSWORD in the protected
service EnvironmentFile, or schema_password in the private plugin config.
The server URI and TLS configuration are shared with the configured read
directory. Schema writes do not require ALLOW_WRITE=Yes; all three binds
remain separate. For OpenLDAP use schema_format=openldap and
schema_base_dn=cn=schema,cn=config; configure a dedicated bind authorized
for that tree and reachable over verified TLS. Restart after configuring.
At confirmation the module verifies AD RootDSE schemaNamingContext
or OpenLDAP's olcSchemaConfig container before sending the LDAP Add.

Example syntax, substituting unused child OIDs inside your allocated arc:

    /ldap_write schema-attribute aidNote | oid=YOUR_OID.1 | type=string | single=Yes
    /ldap_write confirm TOKEN
    /ldap_write schema-class aidRecord | oid=YOUR_OID.2 | may=aidNote
    /ldap_write confirm TOKEN

The generated LDIF-equivalent fields, including the precise DN, appear
in the preview. Supported attribute syntaxes are string, integer and
boolean; single=Yes/No is mandatory. Class additions are auxiliary
classes with up to six custom MAY attributes (repeat may=NAME).
Both commands accept optional description=TEXT (up to 96 printable ASCII
characters without quotes, backslash or delimiter). No arbitrary schema
LDIF, editing existing attributes/classes, deletion, cache refresh,
structural classes or attaching auxiliary classes to existing classes;
those require the directory's supported administrative tools. On AD,
schema cache/replication may delay availability of new attributes;
check using directory tools before adding dependent classes. The fixture
tests verify protocol fields, not live Samba/AD or OpenLDAP schema validation.

References:
- https://learn.microsoft.com/en-us/windows/win32/ad/extending-the-schema
- https://www.openldap.org/doc/admin26/slapdconf2.html
