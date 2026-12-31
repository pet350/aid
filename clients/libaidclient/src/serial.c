// Part of AID the Artificial Intelligence Daemon
// libaidclient - POSIX serial transport
// By: Peter Talbott
// Assisted by: OpenAI
// 12/2026

#define _DEFAULT_SOURCE
#include "serial.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

static speed_t serial_speed(int baud)
{
    switch (baud) {
        case 1200: return B1200;
        case 2400: return B2400;
        case 4800: return B4800;
        case 9600: return B9600;
        case 19200: return B19200;
        case 38400: return B38400;
        case 57600: return B57600;
        case 115200: return B115200;
#ifdef B230400
        case 230400: return B230400;
#endif
        default: return 0;
    }
}

int aid_serial_valid(const AidSerialSettings *settings)
{
    return settings && serial_speed(settings->baud) &&
        (settings->data_bits == 7 || settings->data_bits == 8) &&
        (settings->stop_bits == 1 || settings->stop_bits == 2) &&
        (settings->parity == 'N' || settings->parity == 'E' || settings->parity == 'O');
}

int aid_serial_open(const char *device, const AidSerialSettings *settings,
                    struct termios *saved)
{
    int descriptor = open(device, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (descriptor < 0) return -1;

    /* Prevent two cooperating client handles from sharing one serial line. */
    if (flock(descriptor, LOCK_EX | LOCK_NB) || tcgetattr(descriptor, saved))
        goto failure;

    struct termios terminal = *saved;
    cfmakeraw(&terminal);
    terminal.c_iflag &= ~(IXON | IXOFF | IXANY);
    terminal.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB);
#ifdef CRTSCTS
    terminal.c_cflag &= ~CRTSCTS;
#endif
    terminal.c_cflag |= CLOCAL | CREAD | (settings->data_bits == 7 ? CS7 : CS8);
    if (settings->stop_bits == 2) terminal.c_cflag |= CSTOPB;
    if (settings->parity != 'N') terminal.c_cflag |= PARENB;
    if (settings->parity == 'O') terminal.c_cflag |= PARODD;
    terminal.c_cc[VMIN] = 1;
    terminal.c_cc[VTIME] = 0;
    speed_t speed = serial_speed(settings->baud);
    if (cfsetispeed(&terminal, speed) || cfsetospeed(&terminal, speed) ||
        tcsetattr(descriptor, TCSANOW, &terminal)) goto failure;

    /* Discard input left from an earlier local client, not future late replies. */
    if (tcflush(descriptor, TCIFLUSH)) {
        aid_serial_close(descriptor, saved);
        return -1;
    }
    return descriptor;

failure:
    close(descriptor);
    return -1;
}

void aid_serial_close(int descriptor, const struct termios *saved)
{
    tcsetattr(descriptor, TCSANOW, saved);
    close(descriptor);
}

static long long serial_milliseconds(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

int aid_serial_send(int descriptor, const char *payload, size_t length,
                    int timeout_seconds, AidClientCancelled cancelled, void *userdata)
{
    long long now = serial_milliseconds();
    if (now < 0) return AID_SERIAL_ERROR;
    long long deadline = now + (long long)timeout_seconds * 1000;
    /* Send both payload and delimiter under one deadline. */
    for (int part = 0; part < 2; ++part) {
        const char *cursor = part ? "\n" : payload;
        size_t remaining = part ? 1 : length;
        while (remaining) {
            if (cancelled && cancelled(userdata)) return AID_SERIAL_CANCELLED;
            now = serial_milliseconds();
            if (now < 0) return AID_SERIAL_ERROR;
            if (now >= deadline) return AID_SERIAL_TIMEOUT;
            int wait = deadline - now > 100 ? 100 : (int)(deadline - now);
            struct pollfd device = { .fd = descriptor, .events = POLLOUT };
            int ready = poll(&device, 1, wait);
            if (!ready || (ready < 0 && errno == EINTR)) continue;
            if (ready < 0 || (device.revents & (POLLERR | POLLHUP | POLLNVAL)))
                return AID_SERIAL_ERROR;
            if (!(device.revents & POLLOUT)) continue;
            ssize_t count = write(descriptor, cursor, remaining);
            if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
                continue;
            if (count <= 0) return AID_SERIAL_ERROR;
            cursor += count;
            remaining -= (size_t)count;
        }
    }
    return 0;
}
