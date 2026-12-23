#ifndef AID_LDAP_AUTH_H
#define AID_LDAP_AUTH_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

/* Configuration strings are owned by the caller and must remain valid while
 * the worker runs. LDAP credentials must never be logged. */
#include "daemon_context.h"

/* Single-slot queue: callers wait for the worker to finish. Never call while
 * holding session, listener, or I/O mutexes. */
int aid_ldap_worker_start(AidLdapWorker *worker, const AidLdapConfig *config);
AidLdapResult aid_ldap_worker_authenticate(AidLdapWorker *worker,
                                             const char *username,
                                             const char *password);
void aid_ldap_worker_stop(AidLdapWorker *worker);

#endif
