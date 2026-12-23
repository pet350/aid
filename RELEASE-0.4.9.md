# AID 0.4.9: DaemonContext LDAP architecture checkpoint

- `DaemonContext` now owns `AidLdapContext ldap`.
- `AidLdapContext` groups `AidLdapConfig config`, `AidLdapWorker worker`, and an enabled flag.
- Public LDAP types moved from `ldap_auth.h` to `daemon_context.h` for the same central substructure model used elsewhere in AID.
- `ldap_auth.h` now exposes the API and includes `daemon_context.h`.
- Version string updated to 0.4.9, version assertions in regression tests updated.
- Existing daemon `make` and `make test` passed in the development environment.

**Scope:** This is a structural checkpoint, NOT completed LDAP integration. LDAP worker is still a prototype and is not yet wired to startup, configuration parsing, or `/enable`. Do not enable LDAP administration in production based on this archive.

Next: finish LDAP configuration, worker lifecycle, session-safe `/enable` authentication, and authorization before 0.5.0.
