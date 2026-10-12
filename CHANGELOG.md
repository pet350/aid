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
