// Part of AID the Artificial Intelligence Daemon
// libaidclient - POSIX serial transport internals
// By: Peter Talbott
// Assisted by: OpenAI
// 12/2026

#ifndef AID_CLIENT_SERIAL_H
#define AID_CLIENT_SERIAL_H

#include <termios.h>
#include "aid_client.h"

typedef struct {
    int baud, data_bits, stop_bits;
    char parity;
} AidSerialSettings;

enum { AID_SERIAL_ERROR = -1, AID_SERIAL_TIMEOUT = -2, AID_SERIAL_CANCELLED = -3 };

int aid_serial_valid(const AidSerialSettings *settings);
int aid_serial_open(const char *device, const AidSerialSettings *settings,
                    struct termios *saved);
void aid_serial_close(int descriptor, const struct termios *saved);
int aid_serial_send(int descriptor, const char *payload, size_t length,
                    int timeout_seconds, AidClientCancelled cancelled, void *userdata);

#endif
