// Part of AID the Artificial Intelligence Daemon
// libaidclient - public client transport API
// By: Peter Talbott
// Assisted by: OpenAI
// 12/2026

#ifndef AID_CLIENT_H
#define AID_CLIENT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define AID_CLIENT_API __attribute__((visibility("default")))
#else
#define AID_CLIENT_API
#endif

#define AID_CLIENT_ABI 1
#define AID_CLIENT_MAX_UDP_PAYLOAD 65507U
#define AID_CLIENT_MAX_STREAM_RESPONSE (1024U * 1024U)
/* Room for the text client's 16 MiB input and encoded memory envelope. */
#define AID_CLIENT_MAX_REQUEST (17U * 1024U * 1024U)

typedef struct AidClient AidClient;

typedef enum {
    AID_CLIENT_UDP_PLAIN = 0,
    AID_CLIENT_UDP_AID1 = 1,
    AID_CLIENT_UNIX = 2
} AidClientTransport;

/* Called synchronously during receive waits. Nonzero requests cancellation. */
typedef int (*AidClientCancelled)(void *userdata);

typedef struct {
    size_t struct_size;
    AidClientTransport transport;
    const char *host;
    const char *port;
    const char *unix_path;
    const char *master_key;
    int timeout_seconds;
    AidClientCancelled cancelled;
    void *userdata;
} AidClientOptions;

/* Initialize all options before use; default encrypted UDP, 127.0.0.1:5555,
 * 60 seconds. The caller must supply a key for encrypted UDP. */
AID_CLIENT_API void aid_client_options_init(AidClientOptions *options);
AID_CLIENT_API const char *aid_client_version(void);

/* Copies options/strings (including the key); callback userdata stays borrowed.
 * Returns NULL on invalid options or allocation failure. No socket opened yet.
 * Each handle belongs to one worker at a time; distinct handles are independent.
 * The library creates no threads, reads no environment and prints nothing. */
AID_CLIENT_API AidClient *aid_client_create(const AidClientOptions *options);
AID_CLIENT_API void aid_client_destroy(AidClient *client);

/* Connect/disconnect. UDP connect associates the socket, not a server handshake.
 * Close and reconnect after a timed-out or otherwise uncertain reply. */
AID_CLIENT_API int aid_client_connect(AidClient *client);
AID_CLIENT_API void aid_client_disconnect(AidClient *client);

/* Send a single line; receive the corresponding reply; or combine the two.
 * Return 0/-1 for connect/send, or an allocated NUL-terminated reply/NULL.
 * No pipelining: only one request in flight. Never treat AID1 as authenticated.
 * Free replies with aid_client_free_response(), not a GUI allocator. */
AID_CLIENT_API int aid_client_send(AidClient *client, const char *request);
AID_CLIENT_API char *aid_client_receive(AidClient *client);
AID_CLIENT_API char *aid_client_exchange(AidClient *client, const char *request);
AID_CLIENT_API void aid_client_free_response(char *response);

/* Diagnostic owned by the handle; valid until its next operation/destruction.
 * No key or request text is included. */
AID_CLIENT_API const char *aid_client_last_error(const AidClient *client);

/* Borrowed POSIX descriptor for existing same-peer TLS download integration.
 * Never close, change flags, or do direct I/O on it. -1 if disconnected. */
AID_CLIENT_API int aid_client_socket_fd(const AidClient *client);

#ifdef __cplusplus
}
#endif
#endif
