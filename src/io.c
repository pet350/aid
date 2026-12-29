// Part of AID the Artificial Intelligence Daemon
// Multi-listener transport manager.
// By: Peter Talbott
// Assisted by: OpenAI

#include "io.h"
#include "logging.h"
#include "crypto.h"
#include "session_manager.h"
#include "commands.h"
#include "ldap_auth.h"
#include <openssl/crypto.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <termios.h>
#include <poll.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>

static void replace_string(gchar **destination, const char *value)
{
    gchar *replacement = value ? strdup(value) : NULL;
    free(*destination);
    *destination = replacement;
}

static gboolean parse_boolean(const char *value)
{
    return value && (!strcasecmp(value, "1") || !strcasecmp(value, "yes") ||
                     !strcasecmp(value, "true") || !strcasecmp(value, "on"));
}

static speed_t baud_rate(int baud)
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
        default: return (speed_t)0;
    }
}

static gchar *decode_terminator(const gchar *encoded_terminator)
{
    if (!encoded_terminator) return strdup("\n");
    size_t encoded_length = strlen(encoded_terminator);
    gchar *decoded_terminator = malloc(encoded_length + 1);
    if (!decoded_terminator) return NULL;

    size_t decoded_length = 0;
    for (size_t character_index = 0; character_index < encoded_length; character_index++) {
        if (encoded_terminator[character_index] == '\\' && character_index + 1 < encoded_length) {
            character_index++;
            switch (encoded_terminator[character_index]) {
                case 'n': decoded_terminator[decoded_length++] = '\n'; break;
                case 'r': decoded_terminator[decoded_length++] = '\r'; break;
                case 't': decoded_terminator[decoded_length++] = '\t'; break;
                case '\\': decoded_terminator[decoded_length++] = '\\'; break;
                default:
                    decoded_terminator[decoded_length++] = '\\';
                    decoded_terminator[decoded_length++] = encoded_terminator[character_index];
                    break;
            }
        } else {
            decoded_terminator[decoded_length++] = encoded_terminator[character_index];
        }
    }
    decoded_terminator[decoded_length] = '\0';
    return decoded_terminator;
}

static int make_nonblocking(int file_descriptor)
{
    int flags = fcntl(file_descriptor, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(file_descriptor, F_SETFL, flags | O_NONBLOCK);
}

static AidListener *find_listener(DaemonContext *daemon_context, const char *name)
{
    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (listener->name && !strcmp(listener->name, name)) return listener;
    }
    return NULL;
}

static int apply_listener_field(AidListener *listener, const char *field, const char *value)
{
    if (!strcasecmp(field, "type")) {
        if (!strcasecmp(value, "udp")) listener->type = AID_IO_UDP;
        else if (!strcasecmp(value, "unix") || !strcasecmp(value, "socket")) listener->type = AID_IO_UNIX;
        else if (!strcasecmp(value, "serial") || !strcasecmp(value, "com")) listener->type = AID_IO_SERIAL;
        else return -1;
    } else if (!strcasecmp(field, "enabled")) listener->enabled = parse_boolean(value);
    else if (!strcasecmp(field, "bind") || !strcasecmp(field, "address") || !strcasecmp(field, "bind_address")) replace_string(&listener->bind_address, value);
    else if (!strcasecmp(field, "port") || !strcasecmp(field, "udp_port")) listener->udp_port = atoi(value);
    else if (!strcasecmp(field, "path") || !strcasecmp(field, "socket") || !strcasecmp(field, "unix_socket")) replace_string(&listener->unix_path, value);
    else if (!strcasecmp(field, "device") || !strcasecmp(field, "serial_device")) replace_string(&listener->serial_device, value);
    else if (!strcasecmp(field, "baud") || !strcasecmp(field, "serial_baud")) listener->baud = atoi(value);
    else if (!strcasecmp(field, "data_bits") || !strcasecmp(field, "serial_data_bits")) listener->data_bits = atoi(value);
    else if (!strcasecmp(field, "stop_bits") || !strcasecmp(field, "serial_stop_bits")) listener->stop_bits = atoi(value);
    else if (!strcasecmp(field, "parity") || !strcasecmp(field, "serial_parity")) {
        if (!strcasecmp(value, "none")) listener->parity = 'N';
        else if (!strcasecmp(value, "even")) listener->parity = 'E';
        else if (!strcasecmp(value, "odd")) listener->parity = 'O';
        else return -1;
    }
    else if (!strcasecmp(field, "terminator") || !strcasecmp(field, "serial_terminator")) replace_string(&listener->terminator, value);
    else if (!strcasecmp(field, "response_terminator") || !strcasecmp(field, "serial_response_terminator")) replace_string(&listener->response_terminator, value);
    else if (!strcasecmp(field, "encryption") || !strcasecmp(field, "encryption_enabled")) {
        listener->encryption_enabled = parse_boolean(value);
        listener->encryption_override_set = TRUE;
    } else return -1;
    return 0;
}

int aid_listener_apply_override(DaemonContext *daemon_context, const char *specification)
{
    if (!daemon_context || !specification) return -1;
    char *copy = strdup(specification);
    if (!copy) return -1;
    char *equals = strchr(copy, '=');
    char *dot = strchr(copy, '.');
    if (!equals || !dot || dot > equals) {
        daemon_context_error(daemon_context, "--listener-override expects NAME.FIELD=VALUE");
        free(copy);
        return -1;
    }
    *equals = '\0';
    *dot = '\0';
    const char *listener_name = copy;
    const char *field = dot + 1;
    const char *value = equals + 1;
    AidListener *listener = find_listener(daemon_context, listener_name);
    if (!listener || apply_listener_field(listener, field, value) != 0) {
        daemon_context_error(daemon_context, "invalid listener override '%s'", specification);
        free(copy);
        return -1;
    }
    free(copy);
    return 0;
}

int aid_io_finalize_listeners(DaemonContext *daemon_context)
{
    if (daemon_context->listeners.count == 0) {
        AidListener *listener = &daemon_context->listeners.entries[0];
        memset(listener, 0, sizeof(*listener));
        listener->initialized = TRUE;
        listener->enabled = TRUE;
        listener->name = strdup("default");
        listener->type = daemon_context->io.type;
        listener->unix_path = daemon_context->io.unix_path ? strdup(daemon_context->io.unix_path) : NULL;
        listener->bind_address = daemon_context->io.bind_address ? strdup(daemon_context->io.bind_address) : NULL;
        listener->serial_device = daemon_context->io.serial_device ? strdup(daemon_context->io.serial_device) : NULL;
        listener->parity = daemon_context->io.parity;
        listener->terminator = daemon_context->io.terminator ? strdup(daemon_context->io.terminator) : strdup("\\n");
        listener->response_terminator = daemon_context->io.response_terminator ? strdup(daemon_context->io.response_terminator) : strdup("\\n");
        listener->udp_port = daemon_context->io.udp_port;
        listener->baud = daemon_context->io.baud;
        listener->data_bits = daemon_context->io.data_bits;
        listener->stop_bits = daemon_context->io.stop_bits;
        listener->fd = -1;
        daemon_context->listeners.count = 1;
        if (!listener->name || !listener->terminator || !listener->response_terminator) {
            daemon_context_error(daemon_context, "out of memory creating default listener");
            return -1;
        }
    }

    if (daemon_context->listeners.count > daemon_context->runtime.max_listeners) {
        daemon_context_error(daemon_context, "configured listeners (%d) exceeds max_listeners (%d)",
                             daemon_context->listeners.count, daemon_context->runtime.max_listeners);
        return -1;
    }

    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (listener->fd == 0) listener->fd = -1;
        if (!listener->name || !*listener->name) {
            daemon_context_error(daemon_context, "listener %d has no name", listener_index);
            return -1;
        }
        if (!listener->encryption_override_set) listener->encryption_enabled = daemon_context->security.enabled;
        if (listener->type == AID_IO_UDP && (listener->udp_port < 1 || listener->udp_port > 65535)) {
            daemon_context_error(daemon_context, "listener '%s' has invalid UDP port %d", listener->name, listener->udp_port);
            return -1;
        }
        if (listener->type == AID_IO_UNIX && (!listener->unix_path || !*listener->unix_path)) {
            daemon_context_error(daemon_context, "listener '%s' requires path= for UNIX sockets", listener->name);
            return -1;
        }
        if (listener->type == AID_IO_SERIAL) {
            if (!listener->serial_device || !*listener->serial_device) {
                daemon_context_error(daemon_context, "listener '%s' requires device= for serial", listener->name);
                return -1;
            }
            if (!baud_rate(listener->baud) || (listener->data_bits != 7 && listener->data_bits != 8) ||
                (listener->stop_bits != 1 && listener->stop_bits != 2)) {
                daemon_context_error(daemon_context, "listener '%s' has invalid serial parameters", listener->name);
                return -1;
            }
        }
        for (int prior_index = 0; prior_index < listener_index; prior_index++) {
            if (!strcmp(listener->name, daemon_context->listeners.entries[prior_index].name)) {
                daemon_context_error(daemon_context, "duplicate listener name '%s'", listener->name);
                return -1;
            }
        }
    }
    return 0;
}

static int configure_serial(AidListener *listener, DaemonContext *daemon_context)
{
    int file_descriptor = open(listener->serial_device, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (file_descriptor < 0) {
        daemon_context_error(daemon_context, "open serial %s: %s", listener->serial_device, strerror(errno));
        return -1;
    }
    struct termios terminal_settings;
    if (tcgetattr(file_descriptor, &terminal_settings) != 0) {
        daemon_context_error(daemon_context, "tcgetattr %s: %s", listener->serial_device, strerror(errno));
        close(file_descriptor);
        return -1;
    }
    cfmakeraw(&terminal_settings);
    cfsetispeed(&terminal_settings, baud_rate(listener->baud));
    cfsetospeed(&terminal_settings, baud_rate(listener->baud));
    terminal_settings.c_cflag |= CLOCAL | CREAD;
    terminal_settings.c_cflag &= ~CSIZE;
    terminal_settings.c_cflag |= listener->data_bits == 7 ? CS7 : CS8;
    if (listener->stop_bits == 2) terminal_settings.c_cflag |= CSTOPB;
    else terminal_settings.c_cflag &= ~CSTOPB;
    terminal_settings.c_cflag &= ~(PARENB | PARODD);
    if (listener->parity == 'E') terminal_settings.c_cflag |= PARENB;
    else if (listener->parity == 'O') terminal_settings.c_cflag |= PARENB | PARODD;
    if (tcsetattr(file_descriptor, TCSANOW, &terminal_settings) != 0) {
        daemon_context_error(daemon_context, "tcsetattr %s: %s", listener->serial_device, strerror(errno));
        close(file_descriptor);
        return -1;
    }
    listener->fd = file_descriptor;
    return 0;
}

static int open_listener(DaemonContext *daemon_context, AidListener *listener)
{
    if (!listener->enabled) {
        AID_INFO(daemon_context, "LISTENER", "listener '%s' disabled", listener->name);
        return 1;
    }

    if (listener->type == AID_IO_SERIAL) {
        if (configure_serial(listener, daemon_context) != 0) return -1;
        AID_INFO(daemon_context, "SERIAL", "listener='%s' device=%s baud=%d data=%d stop=%d parity=%c",
                 listener->name, listener->serial_device, listener->baud, listener->data_bits,
                 listener->stop_bits, listener->parity);
    } else if (listener->type == AID_IO_UDP) {
        int socket_fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (socket_fd < 0) {
            daemon_context_error(daemon_context, "create UDP listener '%s': %s", listener->name, strerror(errno));
            return -1;
        }
        if (make_nonblocking(socket_fd) != 0) {
            daemon_context_error(daemon_context, "make UDP listener '%s' nonblocking: %s", listener->name, strerror(errno));
            close(socket_fd);
            return -1;
        }
        struct sockaddr_in bind_address;
        memset(&bind_address, 0, sizeof(bind_address));
        bind_address.sin_family = AF_INET;
        bind_address.sin_port = htons((uint16_t)listener->udp_port);
        if (!listener->bind_address || !*listener->bind_address || !strcmp(listener->bind_address, "0.0.0.0")) {
            bind_address.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, listener->bind_address, &bind_address.sin_addr) != 1) {
            daemon_context_error(daemon_context, "listener '%s' has invalid IPv4 bind address '%s'",
                                 listener->name, listener->bind_address);
            close(socket_fd);
            return -1;
        }
        if (bind(socket_fd, (struct sockaddr *)&bind_address, sizeof(bind_address)) < 0) {
            daemon_context_error(daemon_context, "bind UDP listener '%s' %s:%d: %s", listener->name,
                                 listener->bind_address ? listener->bind_address : "0.0.0.0",
                                 listener->udp_port, strerror(errno));
            close(socket_fd);
            return -1;
        }
        listener->fd = socket_fd;
        AID_INFO(daemon_context, "UDP", "listener='%s' listening on %s:%d encryption=%s",
                 listener->name, listener->bind_address && *listener->bind_address ? listener->bind_address : "0.0.0.0",
                 listener->udp_port, listener->encryption_enabled ? "enabled" : "disabled");
    } else {
        int socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (socket_fd < 0) {
            daemon_context_error(daemon_context, "create UNIX listener '%s': %s", listener->name, strerror(errno));
            return -1;
        }
        if (make_nonblocking(socket_fd) != 0) {
            daemon_context_error(daemon_context, "make UNIX listener '%s' nonblocking: %s", listener->name, strerror(errno));
            close(socket_fd);
            return -1;
        }
        struct sockaddr_un socket_address;
        memset(&socket_address, 0, sizeof(socket_address));
        socket_address.sun_family = AF_UNIX;
        if (strlen(listener->unix_path) >= sizeof(socket_address.sun_path)) {
            daemon_context_error(daemon_context, "listener '%s' UNIX socket path is too long", listener->name);
            close(socket_fd);
            return -1;
        }
        snprintf(socket_address.sun_path, sizeof(socket_address.sun_path), "%s", listener->unix_path);
        struct stat path_status;
        if (lstat(socket_address.sun_path, &path_status) == 0) {
            if (!S_ISSOCK(path_status.st_mode)) {
                daemon_context_error(daemon_context, "listener '%s' refuses to unlink non-socket path '%s'",
                                     listener->name, socket_address.sun_path);
                close(socket_fd);
                return -1;
            }
            if (unlink(socket_address.sun_path) != 0) {
                daemon_context_error(daemon_context, "unlink stale UNIX socket '%s': %s", socket_address.sun_path, strerror(errno));
                close(socket_fd);
                return -1;
            }
        }
        if (bind(socket_fd, (struct sockaddr *)&socket_address, sizeof(socket_address)) < 0 ||
            chmod(socket_address.sun_path, 0660) < 0 ||
            listen(socket_fd, daemon_context->runtime.max_sessions) < 0) {
            daemon_context_error(daemon_context, "bind/listen UNIX listener '%s' path=%s: %s",
                                 listener->name, listener->unix_path, strerror(errno));
            close(socket_fd);
            unlink(socket_address.sun_path);
            return -1;
        }
        listener->fd = socket_fd;
        AID_INFO(daemon_context, "UNIX", "listener='%s' listening on %s encryption=%s",
                 listener->name, listener->unix_path, listener->encryption_enabled ? "enabled" : "disabled");
    }
    listener->opened = TRUE;
    return 0;
}

static void listener_release_fields(AidListener *listener)
{
    if (!listener) return;
    free(listener->name);
    free(listener->unix_path);
    free(listener->bind_address);
    free(listener->serial_device);
    free(listener->terminator);
    free(listener->response_terminator);
    free(listener->last_error);
    memset(listener, 0, sizeof(*listener));
    listener->fd = -1;
}

static gboolean valid_runtime_listener_name(const char *name)
{
    if (!name || !*name || strlen(name) > 63) return FALSE;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (!( (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
               (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' )) return FALSE;
    }
    return TRUE;
}

static void close_listener_endpoint(AidListener *listener)
{
    if (!listener) return;
    if (listener->fd >= 0) close(listener->fd);
    listener->fd = -1;
    listener->opened = FALSE;
    if (listener->type == AID_IO_UNIX && listener->unix_path) unlink(listener->unix_path);
}

static void retire_serial_sessions(DaemonContext *daemon_context, int listener_index)
{
    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        if (session->active && session->transport_type == AID_IO_SERIAL &&
            session->listener_index == listener_index) {
            session->stopping = TRUE;
            session->connection_open = FALSE;
            session->input_closed = TRUE;
            pthread_cond_signal(&session->condition);
        }
        pthread_mutex_unlock(&session->mutex);
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);
}

static gboolean wait_for_serial_sessions(DaemonContext *daemon_context, int listener_index)
{
    for (int attempt = 0; attempt < 500; attempt++) {
        gboolean active_found = FALSE;
        pthread_mutex_lock(&daemon_context->sessions.mutex);
        for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
            AidSession *session = &daemon_context->sessions.entries[session_index];
            pthread_mutex_lock(&session->mutex);
            if (session->active && session->transport_type == AID_IO_SERIAL &&
                session->listener_index == listener_index) active_found = TRUE;
            pthread_mutex_unlock(&session->mutex);
            if (active_found) break;
        }
        pthread_mutex_unlock(&daemon_context->sessions.mutex);
        if (!active_found) return TRUE;
        usleep(10000);
    }
    return FALSE;
}

int aid_io_listener_add(DaemonContext *daemon_context, const char *type, const char *name,
                        const char *endpoint, const char *extra)
{
    if (!daemon_context || !type || !name || !endpoint || !*endpoint ||
        !valid_runtime_listener_name(name)) return -1;

    pthread_mutex_lock(&daemon_context->listeners.mutex);
    if (daemon_context->listeners.count >= daemon_context->runtime.max_listeners ||
        daemon_context->listeners.count >= AID_MAX_LISTENERS || find_listener(daemon_context, name)) {
        pthread_mutex_unlock(&daemon_context->listeners.mutex);
        return -1;
    }

    AidIoType io_type;
    if (!strcasecmp(type, "udp")) io_type = AID_IO_UDP;
    else if (!strcasecmp(type, "unix")) io_type = AID_IO_UNIX;
    else if (!strcasecmp(type, "serial")) io_type = AID_IO_SERIAL;
    else { pthread_mutex_unlock(&daemon_context->listeners.mutex); return -1; }

    AidListener candidate;
    memset(&candidate, 0, sizeof(candidate));
    candidate.initialized = TRUE;
    candidate.enabled = TRUE;
    candidate.type = io_type;
    candidate.name = strdup(name);
    candidate.fd = -1;
    candidate.encryption_enabled = io_type == AID_IO_UDP ? daemon_context->security.enabled : FALSE;
    candidate.parity = 'N';
    candidate.baud = 115200;
    candidate.data_bits = 8;
    candidate.stop_bits = 1;
    candidate.terminator = strdup("\\n");
    candidate.response_terminator = strdup("\\n");
    if (io_type == AID_IO_UDP) {
        char *end = NULL;
        long port = strtol(endpoint, &end, 10);
        if (!end || *end || port < 1 || port > 65535) goto invalid_candidate;
        candidate.udp_port = (gint)port;
        candidate.bind_address = strdup(extra && *extra ? extra : "0.0.0.0");
    } else if (io_type == AID_IO_UNIX) {
        candidate.unix_path = strdup(endpoint);
    } else {
        candidate.serial_device = strdup(endpoint);
        if (extra && *extra) {
            char *end = NULL;
            long baud = strtol(extra, &end, 10);
            if (!end || *end || baud < 1200 || baud > 230400 || baud_rate((int)baud) == (speed_t)0) goto invalid_candidate;
            candidate.baud = (gint)baud;
        }
    }
    if (!candidate.name || !candidate.terminator || !candidate.response_terminator ||
        (io_type == AID_IO_UDP && !candidate.bind_address) ||
        (io_type == AID_IO_UNIX && !candidate.unix_path) ||
        (io_type == AID_IO_SERIAL && !candidate.serial_device)) goto invalid_candidate;

    /* Publish only after validation, then open the endpoint in place. */
    int slot = daemon_context->listeners.count;
    daemon_context->listeners.entries[slot] = candidate;
    daemon_context->listeners.count++;
    if (open_listener(daemon_context, &daemon_context->listeners.entries[slot]) != 0) {
        close_listener_endpoint(&daemon_context->listeners.entries[slot]);
        listener_release_fields(&daemon_context->listeners.entries[slot]);
        daemon_context->listeners.count--;
        pthread_mutex_unlock(&daemon_context->listeners.mutex);
        return -2;
    }
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return 0;

invalid_candidate:
    listener_release_fields(&candidate);
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return -1;
}

int aid_io_listener_stop(DaemonContext *daemon_context, const char *name)
{
    if (!daemon_context || !name) return -1;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    AidListener *listener = find_listener(daemon_context, name);
    if (!listener) { pthread_mutex_unlock(&daemon_context->listeners.mutex); return -1; }
    int listener_index = (int)(listener - daemon_context->listeners.entries);
    if (listener->type == AID_IO_SERIAL) retire_serial_sessions(daemon_context, listener_index);
    close_listener_endpoint(listener);
    listener->enabled = FALSE;
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return 0;
}

int aid_io_listener_reset(DaemonContext *daemon_context, const char *name)
{
    if (!daemon_context || !name) return -1;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    AidListener *listener = find_listener(daemon_context, name);
    if (!listener) { pthread_mutex_unlock(&daemon_context->listeners.mutex); return -1; }
    int listener_index = (int)(listener - daemon_context->listeners.entries);
    if (listener->type == AID_IO_SERIAL) {
        retire_serial_sessions(daemon_context, listener_index);
        close_listener_endpoint(listener);
        listener->enabled = FALSE;
        if (!wait_for_serial_sessions(daemon_context, listener_index)) {
            pthread_mutex_unlock(&daemon_context->listeners.mutex);
            return -2;
        }
    } else {
        close_listener_endpoint(listener);
    }
    listener->enabled = TRUE;
    free(listener->last_error);
    listener->last_error = NULL;
    int result = open_listener(daemon_context, listener);
    if (result != 0) {
        listener->opened = FALSE;
        listener->last_error = daemon_context->error.last_error ? strdup(daemon_context->error.last_error) : strdup("listener reset failed");
        pthread_mutex_unlock(&daemon_context->listeners.mutex);
        return -2;
    }
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return 0;
}

int aid_io_open(DaemonContext *daemon_context)
{
    int opened_count = 0;
    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (open_listener(daemon_context, listener) == 0) opened_count++;
        else {
            listener->opened = FALSE;
            listener->last_error = daemon_context->error.last_error ? strdup(daemon_context->error.last_error) : strdup("listener startup failed");
            AID_ERROR(daemon_context, "LISTENER", "listener='%s' failed to start; other listeners will continue: %s",
                      listener->name, listener->last_error ? listener->last_error : "unknown error");
        }
    }
    if (opened_count == 0) {
        daemon_context_error(daemon_context, "no listeners could be started");
        return -1;
    }
    AID_INFO(daemon_context, "LISTENER", "%d listener(s) active", opened_count);
    return 0;
}

static int ensure_session_buffer(AidSession *session, size_t additional_bytes)
{
    if (additional_bytes > AID_SESSION_BUFFER_MAX || session->input_length > AID_SESSION_BUFFER_MAX - additional_bytes) return -1;
    size_t required_capacity = session->input_length + additional_bytes + 1;
    if (required_capacity <= session->input_capacity) return 0;
    size_t new_capacity = session->input_capacity ? session->input_capacity : 8192;
    while (new_capacity < required_capacity) {
        if (new_capacity > (AID_SESSION_BUFFER_MAX + 1) / 2) { new_capacity = AID_SESSION_BUFFER_MAX + 1; break; }
        new_capacity *= 2;
    }
    if (new_capacity > AID_SESSION_BUFFER_MAX + 1) return -1;
    gchar *new_buffer = realloc(session->input_buffer, new_capacity);
    if (!new_buffer) return -1;
    session->input_buffer = new_buffer;
    session->input_capacity = new_capacity;
    return 0;
}

static int enqueue_buffered_request(DaemonContext *daemon_context, AidSession *session, size_t request_length)
{
    if (request_length == 0) return 0;
    if (session->listener_index < 0 || session->listener_index >= daemon_context->listeners.count) return -1;
    AidListener *listener = &daemon_context->listeners.entries[session->listener_index];

    char *request_payload = malloc(request_length + 1);
    if (!request_payload) return -1;
    memcpy(request_payload, session->input_buffer, request_length);
    request_payload[request_length] = '\0';

    char *decrypted_payload = request_payload;
    if (listener->encryption_enabled) {
        decrypted_payload = aid_transport_decrypt(request_payload,
                                                   daemon_context->security.master_key ? daemon_context->security.master_key : "");
        free(request_payload);
        if (!decrypted_payload) {
            AID_WARN(daemon_context, "CRYPTO", "listener='%s' session=%llu rejected invalid encrypted payload",
                     listener->name, (unsigned long long)session->session_id);
            return -1;
        }
    }

    char *command_response = NULL;
    if (aid_ldap_handle_input(daemon_context, session, decrypted_payload, &command_response)) {
        int send_result = command_response ? aid_io_send_session(daemon_context, session, command_response) : 0;
        OPENSSL_cleanse(decrypted_payload, strlen(decrypted_payload));
        OPENSSL_cleanse(session->input_buffer, request_length);
        free(decrypted_payload);
        free(command_response);
        return send_result;
    }
    command_response = aid_commands_handle_session(daemon_context, session, decrypted_payload);
    if (command_response) {
        int send_result = aid_io_send_session(daemon_context, session, command_response);
        free(command_response);
        free(decrypted_payload);
        return send_result;
    }

    int result = aid_session_manager_enqueue(daemon_context, session, decrypted_payload);
    if (result == -3) {
        aid_io_send_session(daemon_context, session, "% Invalid memory request or privileged session.");
        result = 0;
    }
    if (result == -2) {
        aid_io_send_session(daemon_context, session, "AID: request queue full; try again later.");
        result = 0;
    }
    free(decrypted_payload);
    return result;
}

static int process_stream_input(DaemonContext *daemon_context, AidSession *session, gboolean end_of_stream)
{
    AidListener *listener = &daemon_context->listeners.entries[session->listener_index];
    gchar *decoded_terminator = decode_terminator(listener->terminator);
    if (!decoded_terminator) return -1;
    size_t terminator_length = strlen(decoded_terminator);
    gboolean use_terminator = terminator_length > 0;

    for (;;) {
        if (session->input_length == 0) break;
        if (use_terminator) {
            char *terminator_position = strstr(session->input_buffer, decoded_terminator);
            if (!terminator_position) break;
            size_t request_length = (size_t)(terminator_position - session->input_buffer);
            if (enqueue_buffered_request(daemon_context, session, request_length) != 0) {
                free(decoded_terminator);
                return -1;
            }
            size_t consumed_length = request_length + terminator_length;
            size_t remaining_length = session->input_length - consumed_length;
            memmove(session->input_buffer, session->input_buffer + consumed_length, remaining_length);
            session->input_length = remaining_length;
            OPENSSL_cleanse(session->input_buffer + remaining_length, consumed_length + 1);
            continue;
        }
        if (!end_of_stream) break;
        if (enqueue_buffered_request(daemon_context, session, session->input_length) != 0) {
            free(decoded_terminator);
            return -1;
        }
        session->input_length = 0;
        session->input_buffer[0] = '\0';
        break;
    }
    free(decoded_terminator);
    return 0;
}

static int read_session_stream(DaemonContext *daemon_context, AidSession *session)
{
    char read_buffer[65536];
    int file_descriptor = session->client_fd;
    AidListener *listener = &daemon_context->listeners.entries[session->listener_index];
    gboolean end_of_stream = FALSE;
    for (;;) {
        ssize_t bytes_read = read(file_descriptor, read_buffer, sizeof(read_buffer));
        if (bytes_read > 0) {
            if (ensure_session_buffer(session, (size_t)bytes_read) != 0) {
                AID_ERROR(daemon_context, "IO", "session=%llu input exceeds %u-byte buffer",
                          (unsigned long long)session->session_id, AID_SESSION_BUFFER_MAX);
                return -1;
            }
            memcpy(session->input_buffer + session->input_length, read_buffer, (size_t)bytes_read);
            session->input_length += (size_t)bytes_read;
            session->input_buffer[session->input_length] = '\0';
            if (process_stream_input(daemon_context, session, FALSE) != 0) return -1;
            continue;
        }
        if (bytes_read == 0) {
            if (listener->type == AID_IO_SERIAL) break;
            end_of_stream = TRUE;
            break;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        if (errno == EINTR) continue;
        return -1;
    }
    if (end_of_stream) {
        if (process_stream_input(daemon_context, session, TRUE) != 0) return -1;
        pthread_mutex_lock(&session->mutex);
        session->input_closed = TRUE;
        pthread_cond_signal(&session->condition);
        pthread_mutex_unlock(&session->mutex);
    }
    return end_of_stream ? 1 : 0;
}

static int accept_unix_clients(DaemonContext *daemon_context, AidListener *listener, int listener_index)
{
    int accepted_clients = 0;
    for (;;) {
        int client_fd = accept(listener->fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            return -1;
        }
        if (make_nonblocking(client_fd) != 0) { close(client_fd); continue; }
        AidSession *session = aid_session_create(daemon_context, AID_IO_UNIX, client_fd, NULL, 0, listener_index);
        if (!session) { close(client_fd); continue; }
        accepted_clients++;
    }
    return accepted_clients;
}

static int service_udp(DaemonContext *daemon_context, AidListener *listener, int listener_index)
{
    for (;;) {
        char packet_buffer[65536];
        struct sockaddr_storage peer_address;
        socklen_t peer_length = sizeof(peer_address);
        ssize_t received_bytes = recvfrom(listener->fd, packet_buffer, sizeof(packet_buffer) - 1, 0,
                                           (struct sockaddr *)&peer_address, &peer_length);
        if (received_bytes < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            if (errno == EINTR) continue;
            daemon_context_error(daemon_context, "UDP recvfrom listener '%s': %s", listener->name, strerror(errno));
            return -1;
        }
        packet_buffer[received_bytes] = '\0';
        char *payload = packet_buffer;
        char *decrypted_payload = NULL;
        if (listener->encryption_enabled) {
            decrypted_payload = aid_transport_decrypt(packet_buffer,
                                                       daemon_context->security.master_key ? daemon_context->security.master_key : "");
            if (!decrypted_payload) {
                AID_WARN(daemon_context, "CRYPTO", "listener='%s' rejected invalid encrypted UDP payload", listener->name);
                continue;
            }
            payload = decrypted_payload;
        }
        AidSession *session = aid_session_find_udp(daemon_context, &peer_address, peer_length, listener_index);
        if (!session) {
            session = aid_session_create(daemon_context, AID_IO_UDP, -1, &peer_address, peer_length, listener_index);
            if (!session) { free(decrypted_payload); continue; }
        }
        char *command_response = NULL;
        if (aid_ldap_handle_input(daemon_context, session, payload, &command_response)) {
            if (command_response) aid_io_send_session(daemon_context, session, command_response);
            OPENSSL_cleanse(payload, strlen(payload));
            free(command_response);
            free(decrypted_payload);
            continue;
        }
        command_response = aid_commands_handle_session(daemon_context, session, payload);
        if (command_response) {
            aid_io_send_session(daemon_context, session, command_response);
            free(command_response);
        } else {
            int enqueue_result = aid_session_manager_enqueue(daemon_context, session, payload);
            if (enqueue_result == -3) aid_io_send_session(daemon_context, session, "% Invalid memory request or privileged session.");
            if (enqueue_result == -2) aid_io_send_session(daemon_context, session, "AID: request queue full; try again later.");
        }
        free(decrypted_payload);
    }
}

static AidSession *find_serial_session(DaemonContext *daemon_context, int listener_index)
{
    AidSession *found_session = NULL;
    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean matches = session->active && session->transport_type == AID_IO_SERIAL &&
                           session->listener_index == listener_index;
        pthread_mutex_unlock(&session->mutex);
        if (matches) {
            found_session = session;
            break;
        }
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);
    return found_session;
}

static int aid_io_service_locked(DaemonContext *daemon_context, int timeout_ms)
{
    struct pollfd poll_descriptors[AID_MAX_LISTENERS + AID_MAX_SESSIONS + 1];
    int descriptor_listener_index[AID_MAX_LISTENERS + AID_MAX_SESSIONS + 1];
    AidSession *descriptor_session[AID_MAX_LISTENERS + AID_MAX_SESSIONS + 1];
    guint64 descriptor_session_id[AID_MAX_LISTENERS + AID_MAX_SESSIONS + 1];
    nfds_t descriptor_count = 0;

    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (!listener->opened || listener->fd < 0) continue;
        poll_descriptors[descriptor_count].fd = listener->fd;
        poll_descriptors[descriptor_count].events = POLLIN | POLLERR | POLLHUP;
        poll_descriptors[descriptor_count].revents = 0;
        descriptor_listener_index[descriptor_count] = listener_index;
        descriptor_session[descriptor_count] = NULL;
        descriptor_count++;
    }

    pthread_mutex_lock(&daemon_context->sessions.mutex);
    for (int session_index = 0; session_index < daemon_context->runtime.max_sessions; session_index++) {
        AidSession *session = &daemon_context->sessions.entries[session_index];
        pthread_mutex_lock(&session->mutex);
        gboolean active_unix_session = session->active && !session->stopping && !session->input_closed &&
            session->transport_type == AID_IO_UNIX && session->client_fd >= 0;
        int client_fd = session->client_fd;
        guint64 session_id = session->session_id;
        pthread_mutex_unlock(&session->mutex);
        if (!active_unix_session) continue;
        if (descriptor_count >= AID_MAX_LISTENERS + AID_MAX_SESSIONS) break;
        poll_descriptors[descriptor_count].fd = client_fd;
        poll_descriptors[descriptor_count].events = POLLIN | POLLHUP | POLLERR;
        poll_descriptors[descriptor_count].revents = 0;
        descriptor_listener_index[descriptor_count] = -1;
        descriptor_session[descriptor_count] = session;
        descriptor_session_id[descriptor_count] = session_id;
        descriptor_count++;
    }
    pthread_mutex_unlock(&daemon_context->sessions.mutex);

    /* Do not hold listeners_mutex during a blocking wait. Session workers
     * need this mutex to send responses to clients. Reacquire it before
     * inspecting listener state or processing ready descriptors. */
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    int poll_result = poll(poll_descriptors, descriptor_count, timeout_ms);
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    if (poll_result < 0) return errno == EINTR ? 0 : -1;
    if (poll_result == 0) return 0;

    /* Reap expired peers before dispatching a new datagram; an idle peer
     * must not silently renew expired privilege just by sending again. */
    aid_session_manager_service(daemon_context);

    for (nfds_t descriptor_index = 0; descriptor_index < descriptor_count; descriptor_index++) {
        short events = poll_descriptors[descriptor_index].revents;
        if (!(events & (POLLIN | POLLHUP | POLLERR))) continue;
        int listener_index = descriptor_listener_index[descriptor_index];
        if (listener_index < 0) {
            AidSession *session = descriptor_session[descriptor_index];
            if (!session) continue;
            pthread_mutex_lock(&session->mutex);
            gboolean descriptor_still_matches = session->active && !session->stopping && !session->input_closed &&
                                                session->session_id == descriptor_session_id[descriptor_index] &&
                                                session->transport_type == AID_IO_UNIX &&
                                                session->client_fd == poll_descriptors[descriptor_index].fd;
            pthread_mutex_unlock(&session->mutex);
            if (!descriptor_still_matches) continue;
            if (read_session_stream(daemon_context, session) < 0) aid_session_close(daemon_context, session);
            continue;
        }

        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (!listener->opened || listener->fd < 0 || listener->fd != poll_descriptors[descriptor_index].fd) continue;
        if (events & (POLLERR | POLLHUP)) {
            AID_WARN(daemon_context, "LISTENER", "listener='%s' reported poll error/hangup", listener->name);
        }
        if (!(events & POLLIN)) continue;
        if (listener->type == AID_IO_UDP) {
            if (service_udp(daemon_context, listener, listener_index) != 0) {
                listener->opened = FALSE;
                close(listener->fd);
                listener->fd = -1;
            }
        } else if (listener->type == AID_IO_UNIX) {
            if (accept_unix_clients(daemon_context, listener, listener_index) < 0) {
                AID_ERROR(daemon_context, "LISTENER", "accept failed for '%s': %s", listener->name, strerror(errno));
            }
        } else {
            AidSession *serial_session = find_serial_session(daemon_context, listener_index);
            if (!serial_session) {
                serial_session = aid_session_create(daemon_context, AID_IO_SERIAL, listener->fd, NULL, 0, listener_index);
            }
            if (serial_session && read_session_stream(daemon_context, serial_session) < 0) {
                AID_ERROR(daemon_context, "SERIAL", "read failed for listener '%s': %s", listener->name, strerror(errno));
                aid_session_close(daemon_context, serial_session);
            }
        }
    }
    return poll_result;
}

int aid_io_service(DaemonContext *daemon_context, int timeout_ms)
{
    if (!daemon_context) return -1;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    int result = aid_io_service_locked(daemon_context, timeout_ms);
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return result;
}

static int write_all_nonblocking(int file_descriptor, const char *data, size_t data_length)
{
    size_t remaining_bytes = data_length;
    const char *write_pointer = data;
    while (remaining_bytes > 0) {
        ssize_t written_bytes = write(file_descriptor, write_pointer, remaining_bytes);
        if (written_bytes > 0) {
            write_pointer += written_bytes;
            remaining_bytes -= (size_t)written_bytes;
            continue;
        }
        if (written_bytes < 0 && errno == EINTR) continue;
        if (written_bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd output_poll = { file_descriptor, POLLOUT, 0 };
            int poll_result = poll(&output_poll, 1, 10000);
            if (poll_result > 0 && (output_poll.revents & POLLOUT)) continue;
            return -1;
        }
        return -1;
    }
    return 0;
}

static int aid_io_send_session_locked(DaemonContext *daemon_context, AidSession *session, const char *response)
{
    if (!daemon_context || !session || !response || session->listener_index < 0 ||
        session->listener_index >= daemon_context->listeners.count) return -1;
    AidListener *listener = &daemon_context->listeners.entries[session->listener_index];
    char *encrypted_response = NULL;
    const char *wire_response = response;
    if (listener->encryption_enabled) {
        encrypted_response = aid_transport_encrypt(response,
                                                    daemon_context->security.master_key ? daemon_context->security.master_key : "");
        if (!encrypted_response) {
            daemon_context_error(daemon_context, "could not encrypt I/O response");
            return -1;
        }
        wire_response = encrypted_response;
    }

    int result = -1;
    if (session->transport_type == AID_IO_UDP) {
        if (session->udp_peer_len > 0 && listener->fd >= 0) {
            ssize_t bytes_sent = sendto(listener->fd, wire_response, strlen(wire_response), 0,
                                        (struct sockaddr *)&session->udp_peer, session->udp_peer_len);
            result = bytes_sent < 0 ? -1 : 0;
        }
    } else {
        int client_fd;
        if (session->transport_type == AID_IO_SERIAL) client_fd = listener->fd;
        else {
            pthread_mutex_lock(&session->mutex);
            client_fd = session->client_fd;
            pthread_mutex_unlock(&session->mutex);
        }
        if (client_fd >= 0 && write_all_nonblocking(client_fd, wire_response, strlen(wire_response)) == 0) {
            gchar *decoded_response_terminator = decode_terminator(listener->response_terminator);
            if (decoded_response_terminator) {
                size_t terminator_length = strlen(decoded_response_terminator);
                if (terminator_length == 0 || write_all_nonblocking(client_fd, decoded_response_terminator, terminator_length) == 0) result = 0;
                free(decoded_response_terminator);
            }
        }
    }
    free(encrypted_response);
    return result;
}

int aid_io_send_session(DaemonContext *daemon_context, AidSession *session, const char *response)
{
    if (!daemon_context) return -1;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    int result = aid_io_send_session_locked(daemon_context, session, response);
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
    return result;
}

/* Serialize the final authorization check with the listener loop, which
 * handles /disable and local /enable; never hold session mutex during send. */
int aid_io_send_restricted(DaemonContext *dc, AidSession *session, const char *response,
                           guint64 auth_generation)
{
    pthread_mutex_lock(&dc->listeners.mutex);
    pthread_mutex_lock(&session->mutex);
    gboolean authorized = !session->stopping &&
        session->privilege_level == AID_PRIVILEGE_ENABLE &&
        session->auth.generation == auth_generation;
    pthread_mutex_unlock(&session->mutex);
    int result = aid_io_send_session_locked(dc, session, authorized ? response :
        "% LDAP-assisted response discarded: privilege changed.");
    pthread_mutex_unlock(&dc->listeners.mutex);
    return result;
}

void aid_io_close(DaemonContext *daemon_context)
{
    if (!daemon_context) return;
    pthread_mutex_lock(&daemon_context->listeners.mutex);
    for (int listener_index = 0; listener_index < daemon_context->listeners.count; listener_index++) {
        AidListener *listener = &daemon_context->listeners.entries[listener_index];
        if (listener->fd >= 0) close(listener->fd);
        listener->fd = -1;
        listener->opened = FALSE;
        if (listener->type == AID_IO_UNIX && listener->unix_path) unlink(listener->unix_path);
    }
    pthread_mutex_unlock(&daemon_context->listeners.mutex);
}
