/* AID LDAP administration plugin. By Peter Talbott, assisted by OpenAI. */
#ifndef AID_DIRECTORY_PLUGIN_H
#define AID_DIRECTORY_PLUGIN_H

#include "aid_plugin.h"
#include <ldap.h>
#include <stdbool.h>
#include <stddef.h>

#define LDAP_PLUGIN_VERSION "0.2.0"
#define LDAP_PLUGIN_MAX_CONFIG 16384
#define LDAP_PLUGIN_MAX_DN 2048
#define LDAP_PLUGIN_MAX_FILTER 2048
#define LDAP_PLUGIN_MAX_ENTRIES 100

typedef struct {
    bool use_system_ldap;
    bool allow_ai_read; /* Explicit permission to disclose read results to provider. */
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
    LdapPluginConfig config; /* Immutable after initialization. */
} LdapPluginContext;

typedef struct {
    LDAP *connection; /* Owned by this invocation's session worker. */
    AIDPluginIO *io;
    bool truncated;
} LdapRequestContext;

int ldap_plugin_config_load(LdapPluginContext *context, const AIDPluginHost *host);
void ldap_plugin_config_free(LdapPluginContext *context);
int ldap_plugin_connect(const LdapPluginContext *context, LdapRequestContext *request);
void ldap_plugin_disconnect(LdapRequestContext *request);
void ldap_plugin_append(LdapRequestContext *request, const char *format, ...);
void ldap_plugin_value(LdapRequestContext *request, const char *value, size_t length);
int ldap_plugin_query_at(const LdapPluginContext *context, LdapRequestContext *request,
                         const char *command, const char *arguments, const char *search_base);
int ldap_plugin_query(const LdapPluginContext *context, LdapRequestContext *request,
                      const char *command, const char *arguments);
#endif
