// Part of AID the Artificial Intelligence Daemon
// session_manager.h
// Header file for handling multiple AI sessions at once
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_SESSION_MANAGER_H
#define AID_SESSION_MANAGER_H

#include "daemon_context.h"

void aid_session_manager_start(DaemonContext *daemon_context);

int aid_session_manager_enqueue(DaemonContext *daemon_context,
                                AidSession *session,
                                const char *payload);

/* Main I/O loop only: retire expired idle UDP sessions and reap stopped workers. */
void aid_session_manager_service(DaemonContext *daemon_context);
void aid_session_touch(AidSession *session);

void aid_session_manager_stop(DaemonContext *daemon_context);

void aid_session_manager_wait(DaemonContext *daemon_context);

AidSession *aid_session_find_udp(DaemonContext *daemon_context,
                                 const struct sockaddr_storage *peer,
                                 socklen_t peer_length,
                                 int listener_index);

AidSession *aid_session_create(DaemonContext *daemon_context,
                               AidIoType transport_type,
                               int client_fd,
                               const struct sockaddr_storage *peer,
                               socklen_t peer_length,
                               int listener_index);

void aid_session_close(DaemonContext *daemon_context, AidSession *session);

const char *aid_session_transport_name(AidIoType transport_type);

#endif
