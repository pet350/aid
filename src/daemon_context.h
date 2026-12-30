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
#include <stdbool.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <pthread.h>
#include <time.h>
#include "aid_types.h"
#include "../common/conversation.h"
#include "../include/aid_plugin.h"
#include "../common/file_protocol.h"
#include <netinet/in.h>

#define AID_MAX_PLUGINS 32
#define AID_LDAP_USERNAME_MAX 256
#define AID_LDAP_PASSWORD_MAX 1024
#define AID_MAX_SESSIONS 32
#define AID_MAX_LISTENERS 32
#define AID_DEFAULT_AI_WORKERS 8
#define AID_DEFAULT_QUEUED_REQUESTS 8
#define AID_SESSION_BUFFER_MAX (16U * 1024U * 1024U)
#define AID_DEFAULT_SESSION_IDLE_TIMEOUT 1800U
#define AID_MAX_SESSION_IDLE_TIMEOUT 604800U
#define AID_DEFAULT_HISTORY_MAX (128U * 1024U)
#define AID_DEFAULT_HISTORY_TURNS 32U
#define AID_MAX_HISTORY_TURNS 4096U

typedef enum {
    AID_IO_UNIX,
    AID_IO_SERIAL,
    AID_IO_UDP
} AidIoType;

typedef struct {
    atomic_bool verbose;
    atomic_bool debug;
    atomic_bool running;

    gboolean initialized;
    gboolean foreground;
    gboolean help_requested;
    gboolean version_requested;
    gboolean dump_config;
    gboolean max_ai_workers_explicit;

    gint max_sessions;
    gint max_ai_workers;
    gint max_queued_requests;
    gint max_listeners;

    size_t session_idle_timeout; /* Seconds, main I/O thread only; zero disables UDP expiry. */
} AidRuntime;

typedef struct {
    pthread_mutex_t mutex;
    gboolean enabled;
    size_t max_bytes;
    size_t max_turns;
    struct {
        gboolean enabled;
        size_t threshold, max_bytes;
    } summary;
} AidMemoryConfig;

typedef struct {
    AidConversation history;
    uint64_t generation;
    struct {
        char *text;
        uint64_t attempts, completed, failed, compacted_turns;
        uint64_t last_attempt_turn;
        uint64_t client_last_attempt; /* Monotonic seconds + 1. */
    } summary;
} AidSessionMemory;

typedef struct {
    atomic_int configured_level;
    atomic_int active_level;
    atomic_bool runtime_override;
} AidLogging;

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
    gchar *last_error;

    gint udp_port;
    gint baud;
    gint data_bits;
    gint stop_bits;
    gint fd;
} AidListener;

typedef struct {
    guint64 requests;
    guint64 successful_requests;
    guint64 failed_requests;
    guint64 bytes_received;
    guint64 bytes_sent;
    guint64 active_sessions;
    guint64 expired_udp_sessions;
    pthread_mutex_t mutex;
} AidStats;

typedef struct {
    gchar *last_error;
} AidError;

typedef struct AidRequest {
    guint64 request_id;
    guint64 auth_generation; /* Authorization snapshot at enqueue. */

    gchar *payload;
    char *client_context; /* Non-NULL for a v1 client-owned context request. */

    gboolean plugin_request;
    gboolean summary_request;
    gboolean privileged_at_enqueue;

    struct AidRequest *next;
} AidRequest;

typedef struct DaemonContext DaemonContext;

typedef enum {
    AID_PRIVILEGE_USER = 0,
    AID_PRIVILEGE_ENABLE = 1
} AidPrivilegeLevel;

typedef enum {
    AID_AUTH_IDLE,
    AID_AUTH_USERNAME,
    AID_AUTH_PASSWORD,
    AID_AUTH_PENDING
} AidAuthStage;

typedef struct {
    AidAuthStage stage;
    guint64 generation;
    time_t deadline;
    char username[AID_LDAP_USERNAME_MAX + 1];
} AidSessionAuth;

typedef struct AidSession {
    DaemonContext *owner_context;

    gboolean initialized;
    gboolean active;
    gboolean stopping;
    gboolean thread_started;
    gboolean connection_open;
    gboolean input_closed;
    gboolean request_active;

    gint listener_index;
    gint client_fd;

    gchar *input_buffer;

    AidChunk chunk;
    AidIoType transport_type;
    AidPrivilegeLevel privilege_level;
    AidRequest *request_head;
    AidRequest *request_tail;
    AidSessionAuth auth;
    AidSessionMemory memory;

    guint64 session_id;
    guint64 next_request_id;
    guint64 requests_received;
    guint64 requests_completed;
    guint64 requests_failed;

    struct sockaddr_storage udp_peer;

    socklen_t udp_peer_len;
    uint64_t last_activity_ms; /* Monotonic, protected by session mutex. */

    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;

    size_t input_length;
    size_t input_capacity;
    size_t queued_requests;
} AidSession;

/* LDAP configuration is immutable after startup. Only the LDAP worker
 * owns a live directory connection. Results are delivered by the I/O loop. */
typedef struct {
    gchar *server_uri;
    gchar *base_dn;
    gchar *user_ou;
    gchar *group_ou;
    gchar *username_attribute;
    gchar *required_group;
    gchar *lookup_bind_dn;
    gchar *lookup_password;
    gchar *ca_file;
    int user_scope;
    int group_scope;
    int timeout_seconds;
    gboolean allow_legacy_encrypted;
} AidLdapConfig;

typedef enum {
    AID_LDAP_AUTHORIZED,
    AID_LDAP_DENIED,
    AID_LDAP_ERROR,
    AID_LDAP_SHUTDOWN
} AidLdapResult;

typedef struct {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool running;
    bool stopping;
    bool queued;
    bool working;
    bool completed;
    size_t session_index;
    guint64 session_id;
    guint64 generation;
    char username[AID_LDAP_USERNAME_MAX + 1];
    char password[AID_LDAP_PASSWORD_MAX + 1];
    AidLdapResult result;
} AidLdapWorker;

typedef struct {
    AidLdapConfig config;
    AidLdapWorker worker;
    gboolean enabled;
} AidLdapContext;

/* One registry for native plugin metadata, state and callback dispatch. */
typedef struct {
    void *library_handle;
    void *plugin_state;
    const AIDPluginDescriptor *descriptor;
    int library_fd;
    gboolean enabled;
    size_t active_calls;
} AidPlugin;

typedef struct {
    gboolean enabled;
    gboolean ai_tools_enabled;
    gchar *directory;
    pthread_mutex_t mutex;
    size_t count;
    AidPlugin entries[AID_MAX_PLUGINS];
} AidPluginContext;

/* Registry lock protects slot allocation/reuse and session IDs.
 * Individual session state remains protected by each session's mutex. */
typedef struct {
    pthread_mutex_t mutex;
    guint64 next_session_id;
    AidSession entries[AID_MAX_SESSIONS];
} AidSessionRegistry;

/* Retain the recursive listener lock used by the I/O lifecycle helpers. */
typedef struct {
    pthread_mutex_t mutex;
    gint count;
    AidListener entries[AID_MAX_LISTENERS];
} AidListenerRegistry;

/* Shared provider and plugin admission budget. The condition is paired
 * with this mutex; callbacks run after releasing it. */
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    gint active_ai_workers;
} AidFlowControl;

#define AID_FILE_TRANSFER_WORKERS 4
#define AID_FILE_TRANSFER_OFFERS 8

typedef struct {
    bool pending;
    int file_fd;
    int listener_index;
    uint64_t session_id, auth_generation, expires_ms;
    struct in_addr peer_address;
    AidFileMetadata metadata;
} AidFileOffer;

typedef struct {
    int socket_fd;
    unsigned active_connections;
    struct sockaddr_in address;
} AidFileListener;

typedef struct {
    pthread_mutex_t mutex;
    atomic_bool running;
    unsigned worker_count;
    pthread_t workers[AID_FILE_TRANSFER_WORKERS];
    SSL_CTX *tls_context;
    AidFileListener listeners[AID_MAX_LISTENERS];
    AidFileOffer offers[AID_FILE_TRANSFER_OFFERS];
} AidFileTransferContext;

// Daemon Context -- All variables reside in subsystem structures for modularity.
struct DaemonContext {
    AidRuntime runtime;                 // Daemon runtime variables
    AidMemoryConfig memory;             // Daemon Memory Configuration
    AidLogging logging;                 // Daemon logging variables
    AidFiles files;                     // Daemon files used for runtime
    AidProvider provider;               // Daemon AI Provider Configuration
    AidSecurity security;               // Daemon security settings
    AidRetry retry;                     // Daemon AI retry variables
    AidChunk chunk;                     // Daemon Data Chunks
    AidIO io;                           // Daemon Input/Output variables
    AidStats stats;                     // Daemon Statistics
    AidError error;                     // Daemon Error storage
    AidLdapContext ldap;                // Daemon LDAP authentication
    AidPluginContext plugins;           // Daemon Plugin Variables
    AidSessionRegistry sessions;        // Daemon Session Structure Registry Array
    AidListenerRegistry listeners;      // Daemon I/O Listeners (UDP, Unix Socket, Serial)
    AidFlowControl flow_control;        // Daemon flow control and shared worker admission
    AidFileTransferContext transfers;   // Daemon TCP/TLS file delivery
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
