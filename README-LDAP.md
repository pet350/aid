# AID LDAP authentication — 0.4.9-ldap-dev2

This development checkpoint adds one independently scheduled LDAP worker.
It is idle until requested and never performs directory network operations in
the listener loop or an AI worker. LDAP authentication is disabled at runtime
unless configured. A fully validated integration will become 0.5.0.

The separate [ldap.so administration plugin](plugins/ldap/README.md) can
inherit this lookup configuration or use an independent directory. It does
not share the authentication worker or perform writes in version 0.1.1.

## Build

On OpenSUSE install OpenLDAP development headers and libraries (normally
openldap2-devel; verify for your release). Other distributions may name the
package libldap2-dev or libldap-dev. Linker requirements: libldap and liblber.

    make clean
    make -j$(nproc) PREFIX=/usr
    make PREFIX=/usr PYTHON=python3.11 test-ldap
    make PREFIX=/usr install

LDAP is compiled in by default, independently of native plugin support.
For a small OpenWrt or embedded build without LDAP:

    make WITH_LDAP=0 PREFIX=/usr
    make WITH_LDAP=0 PREFIX=/usr install

For a build without either optional subsystem:

    make WITH_LDAP=0 WITH_PLUGINS=0 PREFIX=/usr

The Makefile tracks both switches and automatically rebuilds on changes.
Use the same build-time switches for installation and tests.

No LDAP libraries are needed in that build; enabling LDAP in its config is
a startup error, not a local-password fallback.

## Configuration

Back up aid.conf. Add a new section before the first listener section;
retain existing provider and listener settings. Example values below are
illustrative; use the actual DNs and CA for your directory.

    [ldap]
    enabled=true
    server_uri=ldaps://ldap.example.org:636
    base_dn=dc=example,dc=org
    user_ou=ou=users
    group_ou=ou=groups
    username_attribute=uid
    required_group=aid-admins
    lookup_bind_dn=cn=aid-lookup,ou=services,dc=example,dc=org
    # lookup_password=...
    ca_file=/etc/aid/directory-ca.pem
    user_scope=sub
    group_scope=sub
    timeout_seconds=5
    allow_legacy_encrypted=false

For Samba AD/Active Directory, typically use username_attribute=sAMAccountName.
OU values are relative DNs appended to base_dn (also accepts container
components such as CN=Builtin); omit an OU to search from the base.
Config values are literal trimmed text, so do not put quotation marks around
a group name containing spaces (for example required_group=Domain Admins). Scope may be base, one, or sub. The group is looked up by its CN within
the group search base. Both searches must return exactly one entry. Only
direct member DN membership is supported; nested groups, primary groups,
POSIX memberUid and other group schemas are not supported yet.

The lookup bind requires a dedicated read-only service user with permission
to search the users and groups and compare the group's member attribute.
The supplied user's password is checked via a separate bind as the found DN.
Empty credentials are denied. Referrals are disabled.

Set lookup_password in a root-only (0600) config or use
AID_LDAP_LOOKUP_PASSWORD in a root-only systemd EnvironmentFile; do not put
passwords in git, shell history, or on a command line. The environment
value overrides the config. The effective config dump reports only whether
the lookup password has been configured.

Both ldaps:// and ldap:// are supported. The latter must negotiate StartTLS
before either bind. Certificate verification is mandatory: configure the
correct directory CA or operating-system trust. No unencrypted fallback.
Timeout is per LDAP operation (1–15 seconds), not an overall deadline.
Directory availability is checked on demand.

For troubleshooting, set the global `debug=true` before the section headers
and restart. This now selects DEBUG logging at startup (otherwise INFO).
`/log status` shows the effective level; a privileged `/log level default`
restores that startup level. LDAP operation failures report their stage,
libldap error description and numeric result at WARN even without debug.
Failed option setup also names the LDAP option. Server diagnostic text and
credentials are never included in these LDAP messages.

## Authentication transport

Use the local plaintext UNIX socket (mode 0660) over an SSH session to the
daemon host for the initial real-directory test. The existing AID1 payload
uses encryption without message integrity or replay protection. Plain UDP
and plain serial cannot authenticate. For independently protected, isolated
test transports only, set allow_legacy_encrypted=true; use a disposable
test account. This is not a replacement for authenticated transport.

Once LDAP is enabled, the old local enable hash is ignored, even if LDAP
is unavailable. To recover, an administrator with local OS access can
disable LDAP in the config and restart. There is no remote bypass.

## Test console

Run the prompt-aware local administrative console on the daemon host:

    python3.11 tools/aid-ldap-console.py --socket /run/aid/aid.sock

Enter /enable, then the username and password at their prompts. A successful
login changes AID> to AID#. Password input is hidden, not stored in command
history, or passed on the command line. Use /disable or /quit to leave.
This small console uses the default newline stream terminators; it is
intended for administrative testing, not general AI chat.

The native [aid-text-client 0.1.3 or later](clients/aid-text-client/README.md) now
supports prompt-aware authentication and can also connect to the local
UNIX socket. Build and run from the repository root:

    make -C clients/aid-text-client
    clients/aid-text-client/aid-text-client --socket /run/aid/aid.sock

Keep allow_legacy_encrypted=false for local UNIX authentication. This does
not disable LDAP or ordinary encrypted UDP chat. Only for an independently
protected test link, enable it on the daemon and use the client's explicit
--allow-legacy-ldap on encrypted UDP. It does not turn AID1 into authenticated
encryption.

The administration plugin has a separate, default-off ALLOW_ENCRYPTED_UDP
setting in /etc/aid/plugins/ldap.conf. On an independently protected link,
both that setting and allow_legacy_encrypted=true are needed to authenticate
using LDAP and run manual read-only /ldap commands over encrypted UDP.
The plugin also has a separate default-off ALLOW_AI_READ setting; when
enabled alongside global AI tools, authorized sessions may send read-only
directory query results to the configured provider. See the
[administration plugin documentation](plugins/ldap/README.md).
Neither plugin setting grants enable privilege or changes the authentication
transport policy. Plaintext UDP cannot invoke the administration plugin even
if a session has obtained privileged mode through another authentication method.

Client wire protocol (same connection/session throughout):

- Send /enable; daemon replies Username:.
- Send /auth username USERNAME; daemon replies Password:.
- Send /auth password PASSWORD; no immediate ack. Wait for the final
  success/failure message. Do not manually type this frame into a client
  that echoes or stores history.
- /auth cancel or /disable cancels and drops privilege.
- Authentication frames are always consumed locally, including when no
  authentication is active. Do not send naked passwords.

A single job is admitted at a time; if busy, retry /enable after the worker
finishes. Prompts expire after 120 seconds; the next input is consumed with
an expiry message. Use the directory's password policy/account protections;
per-account daemon rate limiting is future hardening. Session ID and an
authentication generation prevent a cancelled job from granting privilege to
a different or restarted session.

## Tests and limitations

make test-ldap starts a local TLS LDAP protocol fixture using test-only
certificates and the real linked OpenLDAP and AID crypto libraries. It
checks verified LDAPS/StartTLS, CA rejection, user and group ambiguity,
incorrect credentials, non-membership, filter escaping, cancellation,
busy admission and credential isolation. No provider quota is required.
It is not a substitute for testing a real OpenLDAP/Samba AD server with
your actual directory ACLs, TLS trust and group schema. The test console
must also be exercised on the target UNIX socket.

After successful testing, validate the normal Gemini/weather path again
before merging. LDAP configuration storage of listeners is a later feature.
