// Part of AID the Artificial Intelligence Daemon
// io.h
// Header file for handling I/O operations
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_IO_H
#define AID_IO_H

#include "daemon_context.h"

int aid_io_finalize_listeners(DaemonContext *daemon_context);
int aid_listener_apply_override(DaemonContext *daemon_context, const char *specification);
int aid_io_open(DaemonContext *daemon_context);
int aid_io_listener_add(DaemonContext *daemon_context, const char *type, const char *name, const char *endpoint, const char *extra);
int aid_io_listener_stop(DaemonContext *daemon_context, const char *name);
int aid_io_listener_reset(DaemonContext *daemon_context, const char *name);
int aid_io_service(DaemonContext *daemon_context, int timeout_ms);
int aid_io_send_restricted(DaemonContext *dc, AidSession *session, const char *response,
                           guint64 auth_generation);
int aid_io_send_session(DaemonContext *daemon_context, AidSession *session, const char *response);
void aid_io_close(DaemonContext *daemon_context);

#endif
