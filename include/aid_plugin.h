/* AID native plugin SDK, ABI 1. By Peter Talbott, assisted by OpenAI.
 * This header is independent of AID's private daemon structures. */
#ifndef AID_PLUGIN_H
#define AID_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#define AID_PLUGIN_ABI_VERSION 1u
#define AID_PLUGIN_ENTRY "aid_plugin_get_descriptor"
#define AID_PLUGIN_MAX_OPERATIONS 16u
#define AID_PLUGIN_MAX_INPUT 16384u
#define AID_PLUGIN_MAX_OUTPUT 8192u

#define AID_PLUGIN_USER_CALLABLE (1u << 0)
#define AID_PLUGIN_PRIVILEGED    (1u << 1)
/* AI-callable metadata; automatic dispatch also requires AI_JSON_INPUT. */
#define AID_PLUGIN_AI_CALLABLE   (1u << 2)
/* Opt in to structured JSON input for automatic calls. Ordinary calls are
 * non-privileged; restricted reads require a separate flag and policy.
 * For a dual-purpose operation, manual input remains CLI text; AI input
 * is a serialized JSON object. An AI-only operation is also valid. */
#define AID_PLUGIN_AI_JSON_INPUT (1u << 3)
/* Privileged operations limited to local UNIX stream sessions. */
#define AID_PLUGIN_LOCAL_ONLY    (1u << 4)
/* Privileged operations on UNIX, or encrypted UDP with an explicit
 * per-plugin policy. Legacy AID1 encryption does not authenticate packets.
 * A missing policy hook or any return other than 1 denies UDP dispatch.
 * For a restricted AI catalog check, input is NULL. */
#define AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP (1u << 5)
#define AID_PLUGIN_ENCRYPTED_UDP_POLICY "aid_plugin_allow_encrypted_udp"
typedef int (*AIDPluginEncryptedUdpPolicy)(const void *plugin_state,
                                           const char *command,
                                           const char *input);

/* Explicit privileged AI-only read operation. Requires AI_CALLABLE,
 * AI_JSON_INPUT, PRIVILEGED and exactly one of the transport flags above.
 * Catalog and dispatch require a pure per-plugin policy hook returning 1.
 * Never use this flag for a mutating operation.
 * Restricted turns are not retained in daemon conversation history. */
#define AID_PLUGIN_AI_RESTRICTED_READ (1u << 6)
#define AID_PLUGIN_AI_READ_POLICY "aid_plugin_allow_ai_read"
typedef int (*AIDPluginAIReadPolicy)(const void *plugin_state, const char *command);

/* Optional startup hook; the descriptor layout and ABI 1 remain unchanged.
 * Host and referenced strings are borrowed for the duration of initialization
 * only. Copy needed values into plugin-owned state; never log credentials. */
#define AID_PLUGIN_HOST_INIT "aid_plugin_initialize_with_host"
typedef struct {
    const char *server_uri;
    const char *base_dn;
    const char *lookup_bind_dn;
    const char *lookup_password;
    const char *ca_file;
    int timeout_seconds;
    int user_scope;
} AIDPluginSystemLdap;

typedef struct {
    uint32_t struct_size;
    const AIDPluginSystemLdap *system_ldap; /* NULL if unavailable/disabled */
} AIDPluginHost;
typedef int (*AIDPluginHostInitialize)(void **plugin_state, const AIDPluginHost *host);

/* Optional manual-only file offer. Host duplicates the borrowed read-only fd
 * before returning. Return 0 and a one-time offer string, or nonzero on failure.
 * Neither the callback nor its context may be retained after execute returns. */
typedef int (*AIDPluginFileOffer)(void *context, int file_fd, const char *filename,
                                  uint64_t size, const char *sha256, char *output, size_t capacity);

typedef struct {
    uint32_t struct_size;
    uint64_t session_id;
    uint32_t privileged;
    const char *command;        /* Registered slash command, without arguments. */
    const char *input;          /* Arguments, NUL terminated. */
    size_t input_length;
    char *output;              /* Caller-owned buffer, never free or retain. */
    size_t output_capacity;     /* Includes space for NUL. */
    size_t output_length;       /* Set by plugin, excluding NUL. */
    /* Optional ABI-1 tail (check struct_size before accessing). A new
     * privileged epoch invalidates approvals from a previous /enable. */
    uint64_t auth_generation;
    AIDPluginFileOffer offer_file;
    void *file_context;
} AIDPluginIO;

#define AID_PLUGIN_IO_V1_SIZE offsetof(AIDPluginIO, auth_generation)
#define AID_PLUGIN_IO_AUTH_SIZE offsetof(AIDPluginIO, offer_file)

/* Return 0 on success, nonzero on failure. Write a short error to output if
 * possible. Callbacks can run concurrently; protect any shared plugin state.
 * No pointers in AIDPluginIO may be used after execute returns. */
typedef int (*AIDPluginExecute)(void *plugin_state, AIDPluginIO *io);

typedef struct {
    const char *name;           /* Unique within a plugin. */
    const char *command;        /* /lowercase-name, one token. */
    const char *description;
    const char *parameters_json; /* Optional JSON object parameter schema. */
    uint32_t flags;
    AIDPluginExecute execute;
} AIDPluginOperation;

typedef struct {
    uint32_t abi_version;
    uint32_t struct_size;
    const char *name;
    const char *version;
    const char *description;
    const AIDPluginOperation *operations;
    size_t operation_count;
    int (*initialize)(void **plugin_state); /* Optional. Clean up on failure. */
    void (*shutdown)(void *plugin_state);   /* Optional. After workers join. */
} AIDPluginDescriptor;

typedef const AIDPluginDescriptor *(*AIDPluginGetDescriptor)(void);

/* Every module exports this one entry point. Descriptor and strings must
 * remain immutable and valid until unload. Native plugins are trusted code. */
const AIDPluginDescriptor *aid_plugin_get_descriptor(void);

#endif
