/* AID LDAP administration plugin. By Peter Talbott, assisted by OpenAI. */
#ifndef AID_DIRECTORY_PLUGIN_H
#define AID_DIRECTORY_PLUGIN_H

#include "aid_plugin.h"
#include <ldap.h>
#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>
#include <time.h>

#define LDAP_PLUGIN_VERSION "0.4.0"
#define LDAP_PLUGIN_MAX_CONFIG 16384
#define LDAP_PLUGIN_MAX_DN 2048
#define LDAP_PLUGIN_MAX_FILTER 2048
#define LDAP_PLUGIN_MAX_ENTRIES 100
#define LDAP_WRITE_MAX_FIELDS 20
#define LDAP_WRITE_MAX_VALUE 512
#define LDAP_WRITE_MAX_PENDING 32
#ifndef LDAP_WRITE_TTL
#define LDAP_WRITE_TTL 120
#endif
#define LDAP_WRITE_TOKEN_LENGTH 32

typedef enum {
    LDAP_SCHEMA_NONE = 0,
    LDAP_SCHEMA_AD,
    LDAP_SCHEMA_OPENLDAP
} LdapSchemaFormat;

typedef struct {
    bool enabled;
    LdapSchemaFormat format;
    char *base_dn;
    char *bind_dn;
    char *password;
    char *oid_prefix;
    char *name_prefix;
} LdapSchemaConfig;

typedef struct {
    bool use_system_ldap;
    bool allow_ai_read; /* Explicit permission to disclose read results to provider. */
    bool allow_write;
    bool allow_delete;
    bool allow_rename;
    LdapSchemaConfig schema;
    char *write_base_dn;
    char *write_bind_dn;
    char *write_password;
    bool allow_encrypted_udp; /* Explicit legacy read-only opt-in; default false. */
    char *server_uri;
    char *base_dn;
    char *lookup_bind_dn;
    char *lookup_password;
    char *ca_file;
    int timeout_seconds;
    int search_scope;
    int max_search_results;
} LdapPluginConfig;

typedef struct {
    char attribute[32];
    char value[LDAP_WRITE_MAX_VALUE + 1];
} LdapWriteField;

typedef enum {
    LDAP_WRITE_ADD = 0,
    LDAP_WRITE_MODIFY,
    LDAP_WRITE_DELETE,
    LDAP_WRITE_RENAME,
    LDAP_WRITE_SCHEMA_ADD
} LdapWriteKind;

typedef struct {
    LdapWriteKind kind;
    char new_rdn[LDAP_WRITE_MAX_VALUE + 1];
    char dn[LDAP_PLUGIN_MAX_DN + 1];
    size_t field_count;
    LdapWriteField fields[LDAP_WRITE_MAX_FIELDS];
} LdapWriteOperation;

typedef struct {
    uint64_t session_id;
    uint64_t auth_generation;
    time_t expires_at;
    char token[LDAP_WRITE_TOKEN_LENGTH + 1];
    LdapWriteOperation operation;
} LdapPendingWrite;

typedef struct {
    pthread_mutex_t mutex;
    LdapPendingWrite pending[LDAP_WRITE_MAX_PENDING];
} LdapWriteContext;

typedef struct {
    LdapPluginConfig config; /* Immutable after initialization. */
    LdapWriteContext writes;
} LdapPluginContext;

typedef struct {
    LDAP *connection; /* Owned by this invocation's session worker. */
    AIDPluginIO *io;
    bool truncated;
} LdapRequestContext;

int ldap_plugin_config_load(LdapPluginContext *context, const AIDPluginHost *host);
void ldap_plugin_config_free(LdapPluginContext *context);
int ldap_plugin_connect(const LdapPluginContext *context, LdapRequestContext *request);
int ldap_plugin_connect_write(const LdapPluginContext *context, LdapRequestContext *request);
int ldap_plugin_connect_schema(const LdapPluginContext *context, LdapRequestContext *request);
bool ldap_plugin_schema_config_valid(const LdapPluginConfig *config);
bool ldap_plugin_schema_prepare(const LdapPluginConfig *config, const char *input, bool attribute, LdapWriteOperation *operation);
bool ldap_plugin_schema_verify(const LdapPluginContext *context, LdapRequestContext *request);
void ldap_plugin_disconnect(LdapRequestContext *request);
bool ldap_plugin_dn_is_descendant(const char *dn, const char *base);
int ldap_plugin_write(void *plugin_state, AIDPluginIO *io);
void ldap_plugin_append(LdapRequestContext *request, const char *format, ...);
void ldap_plugin_value(LdapRequestContext *request, const char *value, size_t length);
int ldap_plugin_query_at(const LdapPluginContext *context, LdapRequestContext *request,
                         const char *command, const char *arguments, const char *search_base);
int ldap_plugin_query(const LdapPluginContext *context, LdapRequestContext *request,
                      const char *command, const char *arguments);
#endif
