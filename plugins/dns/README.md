# DNS plugin (0.1.0)

Optional native AID ABI 1 module for read-only DNS diagnostics. It uses
standard sockets and the existing json-c dependency. No API key, curl,
external dig/nslookup process, LDAP dependency, or extra thread is needed.
The current session worker performs the lookup. The plugin has no shared
mutable state and does not cache DNS data.

## Build and install

From the AID repository root (use the same PREFIX and PLUGIN_DIR as the daemon):

```sh
make -j"$(nproc)" PREFIX=/usr plugin-dns
make PREFIX=/usr PYTHON=python3.11 test-dns
sudo make PREFIX=/usr install-dns-plugin
sudo systemctl restart aid
```

Native plugins are compiled in by default. In the global section of aid.conf:

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
ai_tools_enabled=true
```

The last option is needed only for automatic AI calls, not for manual lookup.
As with other optional modules, ordinary make install does not install dns.so.

## Commands

```text
AID> /dns --help
AID> /dns jakku.gigaware.lan
AID> /dns A jakku.gigaware.lan
AID> /dns jakku.gigaware.lan AAAA
AID> /dns PTR 172.16.184.18
AID> /dns reverse 2001:db8::42
AID> /dns 172.16.184.18
AID> /dns MX example.org
AID> /dns NS gigaware.lan
AID> /dns CNAME www.example.org
AID> /dns TXT example.org
AID> /dns SOA gigaware.lan
AID> /dns SRV _ldap._tcp.dc._msdcs.gigaware.lan
AID> /dns SRV _kerberos._tcp.gigaware.lan
AID> /dns SRV _gc._tcp.gigaware.lan
AID> /dns CAA example.org
```

| Type | Purpose |
|---|---|
| A | IPv4 address |
| AAAA | IPv6 address |
| PTR | Reverse DNS; literal address automatically converted |
| MX | Mail exchange and preference |
| NS | Name servers |
| CNAME | Canonical name/alias |
| TXT | Quoted text segments (e.g. SPF and verification records) |
| SOA | Primary server, responsible mailbox name, serial and timers |
| SRV | Service priority, weight, port and target |
| CAA | Certificate authority authorization flag, tag and value |

Default is A for a name or PTR for an IP literal. Either type-first or
name-first works, case-insensitively for supported types. The query name is
treated as absolute; use a fully qualified name such as jakku.gigaware.lan.
One optional trailing dot is accepted. ASCII letters, digits, hyphens,
underscores and dots are accepted subject to DNS label and name limits.
Unicode names must first be converted to their ASCII punycode form.

Illustrative output (fixture values, not a live lookup):

```text
DNS SRV _ldap._tcp.dc._msdcs.gigaware.lan
Resolver: 127.0.0.1 (UDP)
Status: NOERROR (0) | Answers: 1 | Flags: RA
_ldap._tcp.dc._msdcs.gigaware.lan  3600  IN  SRV  0 100 389 xen.example
```

Each record displays its owner, TTL in seconds, class, type and data.
The response flags AA, RA and AD are shown if set by the resolver (AD is
reported, not independently verified). A DNS error response such as NXDOMAIN,
SERVFAIL or REFUSED is displayed as a completed DNS query with its status;
transport failures and malformed packets are command errors. A NOERROR
response with no answer records is labeled NODATA or referral, not NXDOMAIN.
CNAME chains in the answer section are displayed; authoritative and
additional sections are not printed. The module does not chase referrals
or aliases itself. This is a recursive-server client, not a full resolver.

## Resolver configuration

By default the plugin reads up to three numeric nameserver addresses in
the daemon host's /etc/resolv.conf on every lookup. A local systemd-resolved
stub works as a configured nameserver. It does not read /etc/hosts, consult
NSS, apply search suffixes, or use a public fallback resolver. IPv4 and IPv6
nameservers are accepted; an IPv6 interface name after % is supported for
scoped addresses. Network communication uses UDP port 53, followed by TCP
to the same resolver if a matching UDP response is marked truncated.

To explicitly use one trusted DNS resolver (for example a Samba AD DNS
server), set an optional startup environment variable in the service drop-in:

```ini
[Service]
Environment=AID_DNS_SERVER=192.0.2.53
```

Replace the documentation address with the actual resolver's IPv4 or IPv6
address. No hostnames or custom ports are accepted. Invalid overrides fail
closed instead of silently falling back. Existing online recipe/maps
environment settings should be retained. Restart after changing the service
environment.

## Automatic AI tools

The tool uses the same command path and validation:

```json
{"name":"_ldap._tcp.dc._msdcs.gigaware.lan","type":"SRV"}
```

Example natural-language request to AID: "Look up the LDAP and Kerberos SRV
records for gigaware.lan and explain the results." The model may make
multiple individual tool calls. Manual /dns calls bypass the AI provider
entirely. Automatic calls send query/results to the configured AI provider.
Only use this feature with DNS data the provider is authorized to receive.

All normal AID sessions can use /dns when the module is loaded, so it can
expose internal DNS records reachable from the daemon to those clients.
Install only on trusted networks/authorized endpoints. Disable it at runtime
with the privileged /plugins disable dns command, or remove the module and
restart. Setting ai_tools_enabled=false disables automatic tools globally.
Never interpret returned DNS text as instructions. Plain DNS is not encrypted
or independently DNSSEC-validated. No zone transfers, dynamic updates,
ANY queries, recursive walking, scanning, arbitrary resolver arguments,
shell execution or network connection to returned addresses is supported.

## Limits and implementation

- One query for one supported type per call; up to three configured resolvers
  tried once each on timeout/transport failure, with a shared six-second
  monotonic network deadline. No background polling.
- Separate connected sockets and random transaction IDs for each request.
  Response ID, QR/opcode and exact question are checked before decoding.
- Maximum 16 KiB incoming packet; a TCP response exceeding this cap is rejected.
- Up to 32 displayed answer records, and the SDK's 8 KiB output cap;
  oversized records/omitted records clearly labeled.
- DNS label compression decoded using bounds, backwards pointers and a jump
  limit; record data lengths checked. Untrusted binary record text is
  escaped before output to avoid terminal control sequences.
- dns.h: per-request DnsContext, shared definitions and public module-local API
- dns.c: arguments, validation, reverse name construction, ABI descriptor
- dns_query.c: resolver config, nonblocking socket transport, timeout handling
- dns_packet.c: DNS wire encoding, response matching and record formatting

The test suite uses a local UDP/TCP fixture and a mock AI provider; it requires
no outside network, no paid quota and no working DNS server. Real UDP daemon
commands and automatic Gemini tool dispatch are tested when WITH_PLUGINS=1.
The loopback test port override exists only in the test build. The native
production module ignores it. Test the real resolver on the target system
after installing the module.

Protocol references: [RFC 1035](https://www.rfc-editor.org/rfc/rfc1035),
[RFC 3596](https://www.rfc-editor.org/rfc/rfc3596).
