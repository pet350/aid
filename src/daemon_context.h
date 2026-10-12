// Part of AID the Artificial Intelligence Daemon
// daemon_context.h
// All data structures that make up DaemonContext
// Shared daemon configuration and independent client/session state.
// By: Peter Talbott
// Assisted by: OpenAI
// 10/2026

#ifndef AID_DAEMON_CONTEXT_H
#define AID_DAEMON_CONTEXT_H

#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <pthread.h>
#include "aid_types.h"

#define AID_MAX_SESSIONS 32
#define AID_MAX_LISTENERS 32
#define AID_DEFAULT_AI_WORKERS 8
#define AID_DEFAULT_QUEUED_REQUESTS 8
#define AID_SESSION_BUFFER_MAX (16U * 1024U * 1024U)
#define AID_DEFAULT_HISTORY_MAX (128U * 1024U)

typedef enum {
    AID_IO_UNIX,
    AID_IO_SERIAL,
    AID_IO_UDP
} AidIoType;

typedef struct {
    gboolean initialized;
    gboolean foreground;
    atomic_bool verbose;
    atomic_bool debug;
    atomic_bool running;
    gboolean help_requested;
    gboolean version_requested;
    gboolean dump_config;
    gint max_sessions;
    gint max_ai_workers;
    gboolean max_ai_workers_explicit;
    gint max_queued_requests;
    gint max_listeners;
    size_t session_history_max;
} AidRuntime;

typedef struct {
    gchar *config_file;
    gchar *pid_file;
    gchar *log_file;
} AidFiles;

typedef struct {
    gchar *api_key;
    gchar *provider;
    gchar *model;
    gchar *base_url;
    gchar *endpoint;
    gchar *auth_header;
    gchar *auth_scheme;
    gchar *query_key_name;
    gboolean api_key_in_query;
} AidProvider;

typedef struct {
    gchar *master_key;
    gchar *enable_password_hash;
    gchar *encrypted_api_key;
    gboolean enabled;
} AidSecurity;

typedef struct {
    gboolean enabled;
    gint max_retries;
    gint delay_sec;
    guint64 total_retries;
} AidRetry;

typedef struct {
    gboolean enabled;
    gboolean was_chunked;
    gboolean processing;
    gboolean complete;
    size_t max_chunk;
    size_t overlap;
    size_t original_size;
    size_t chunk_count;
    size_t current_chunk;
    size_t current_chunk_size;
    size_t total_bytes;
    size_t bytes_processed;
} AidChunk;

typedef struct {
    AidIoType type;
    gchar *unix_path;
    gchar *bind_address;
    gchar *serial_device;
    gchar parity;
    gchar *terminator;
    gchar *response_terminator;
    gint udp_port;
    gint baud;
    gint data_bits;
    gint stop_bits;
    gint fd;
} AidIO;

typedef struct {
    gboolean initialized;
    gboolean enabled;
    gboolean opened;
    gboolean encryption_enabled;
    gboolean encryption_override_set;
    AidIoType type;
    gchar *name;
    gchar *unix_path;
    gchar *bind_address;
    gchar *serial_device;
    gchar parity;
    gchar *terminator;
    gchar *response_terminator;
    gint udp_port;
    gint baud;
    gint data_bits;
    gint stop_bits;
    gint fd;
    gchar *last_error;
} AidListener;

typedef struct {
    guint64 requests;
    guint64 successful_requests;
    guint64 failed_requests;
    guint64 bytes_received;
    guint64 bytes_sent;
    guint64 active_sessions;
    pthread_mutex_t mutex;
} AidStats;

typedef struct {
    gchar *last_error;
} AidError;

typedef struct AidRequest {
    guint64 request_id;
    gchar *payload;
    struct AidRequest *next;
} AidRequest;

typedef struct DaemonContext DaemonContext;

typedef enum {
    AID_PRIVILEGE_USER = 0,
    AID_PRIVILEGE_ENABLE = 1
} AidPrivilegeLevel;

typedef struct AidSession {
    gboolean initialized;
    gboolean active;
    gboolean stopping;
    gboolean thread_started;
    gboolean connection_open;
    gboolean input_closed;
    AidPrivilegeLevel privilege_level;

    guint64 session_id;
    guint64 next_request_id;

    AidIoType transport_type;
    gint listener_index;
    gint client_fd;
    struct sockaddr_storage udp_peer;
    socklen_t udp_peer_len;

    pthread_t thread;
    DaemonContext *owner_context;
    pthread_mutex_t mutex;
    pthread_cond_t condition;

    AidRequest *request_head;
    AidRequest *request_tail;
    size_t queued_requests;

    gchar *input_buffer;
    size_t input_length;
    size_t input_capacity;

    gchar *conversation;
    size_t conversation_length;
    size_t conversation_capacity;

    guint64 requests_received;
    guint64 requests_completed;
    guint64 requests_failed;

    AidChunk chunk;
} AidSession;

struct DaemonContext {
    AidRuntime runtime;
    AidFiles files;
    AidProvider provider;
    AidSecurity security;
    AidRetry retry;
    AidChunk chunk;
    AidIO io;
    AidStats stats;
    AidError error;

    AidSession sessions[AID_MAX_SESSIONS];
    AidListener listeners[AID_MAX_LISTENERS];
    gint listener_count;
    guint64 next_session_id;
    gint active_ai_workers;
    pthread_mutex_t sessions_mutex;
    pthread_mutex_t listeners_mutex;
    pthread_mutex_t log_mutex;
    pthread_mutex_t ai_workers_mutex;
    pthread_cond_t ai_workers_condition;
};


typedef struct {
    char *mem;
    size_t len;
} Mem;

typedef struct {
    DaemonContext *d;
    char *url;
} Req;


void daemon_context_init(DaemonContext *daemon_context);
void daemon_context_free(DaemonContext *daemon_context);
void daemon_context_error(DaemonContext *daemon_context, const char *format, ...);

#endif
