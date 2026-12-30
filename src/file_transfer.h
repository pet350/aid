// Part of AID the Artificial Intelligence Daemon
// file_transfer.h
// Header file for daemon-owned TCP/TLS file delivery
// By: Peter Talbott
// Assisted by: OpenAI

#ifndef AID_FILE_TRANSFER_H
#define AID_FILE_TRANSFER_H
#include "daemon_context.h"

typedef struct {
    DaemonContext *daemon_context;
    AidSession *session;
    uint64_t auth_generation;
} AidFileOfferContext;

int aid_file_transfer_start(DaemonContext *daemon_context);
void aid_file_transfer_stop(DaemonContext *daemon_context);
bool aid_file_transfer_available(AidFileOfferContext *context);
int aid_file_transfer_offer(void *opaque, int file_fd, const char *filename, uint64_t size,
                            const char *sha256, char *response, size_t capacity);
#endif
