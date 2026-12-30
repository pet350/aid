#include "ldap_plugin.h"
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

typedef enum { LDAP_BIND_LOOKUP, LDAP_BIND_RECORD, LDAP_BIND_SCHEMA } LdapBindMode;

static int connect_as(const LdapPluginContext *context, LdapRequestContext *request, LdapBindMode mode)
{
    const LdapPluginConfig *config = &context->config;
    int version = LDAP_VERSION3;
    int require_cert = LDAP_OPT_X_TLS_DEMAND;
    int dereference = LDAP_DEREF_NEVER;
    int new_context = 0;
    struct timeval timeout = {.tv_sec = config->timeout_seconds};
    const char *stage = "initialize";
    int status = ldap_initialize(&request->connection, config->server_uri);
    if (status != LDAP_SUCCESS) goto failed;
    const struct {int option; const void *value;} options[] = {
        {LDAP_OPT_PROTOCOL_VERSION, &version},
        {LDAP_OPT_REFERRALS, LDAP_OPT_OFF},
        {LDAP_OPT_DEREF, &dereference},
        {LDAP_OPT_NETWORK_TIMEOUT, &timeout},
        {LDAP_OPT_TIMEOUT, &timeout},
        {LDAP_OPT_X_TLS_REQUIRE_CERT, &require_cert},
        {LDAP_OPT_X_TLS_CACERTFILE, config->ca_file},
        {LDAP_OPT_X_TLS_NEWCTX, &new_context}
    };
    stage = "connection options";
    for (size_t index = 0; index < sizeof(options)/sizeof(options[0]); ++index) {
        if (options[index].option == LDAP_OPT_X_TLS_CACERTFILE && !config->ca_file)
            continue;
        if (ldap_set_option(request->connection, options[index].option, options[index].value)
            != LDAP_OPT_SUCCESS) {
            status = LDAP_LOCAL_ERROR;
            goto failed;
        }
    }
    stage = "StartTLS";
    if (!strncmp(config->server_uri, "ldap://", 7)) {
        status = ldap_start_tls_s(request->connection, NULL, NULL);
        if (status != LDAP_SUCCESS) goto failed;
    }
    stage = mode == LDAP_BIND_SCHEMA ? "schema bind" :
            mode == LDAP_BIND_RECORD ? "write bind" : "lookup bind";
    char *password = mode == LDAP_BIND_SCHEMA ? config->schema.password :
                     mode == LDAP_BIND_RECORD ? config->write_password : config->lookup_password;
    const char *bind_dn = mode == LDAP_BIND_SCHEMA ? config->schema.bind_dn :
                          mode == LDAP_BIND_RECORD ? config->write_bind_dn : config->lookup_bind_dn;
    struct berval credential = {.bv_val = password, .bv_len = strlen(password)};
    status = ldap_sasl_bind_s(request->connection, bind_dn,
                             LDAP_SASL_SIMPLE, &credential, NULL, NULL, NULL);
    if (status == LDAP_SUCCESS) return 0;
failed:
    ldap_plugin_append(request, "LDAP: %s failed: %s (%d)", stage, ldap_err2string(status), status);
    return -1;
}

int ldap_plugin_connect(const LdapPluginContext *context, LdapRequestContext *request)
{
    return connect_as(context, request, LDAP_BIND_LOOKUP);
}

int ldap_plugin_connect_write(const LdapPluginContext *context, LdapRequestContext *request)
{
    if (!context->config.allow_write || !context->config.write_password)
        return -1;
    return connect_as(context, request, LDAP_BIND_RECORD);
}

int ldap_plugin_connect_schema(const LdapPluginContext *context, LdapRequestContext *request)
{
    if (!context->config.schema.enabled || !context->config.schema.password)
        return -1;
    return connect_as(context, request, LDAP_BIND_SCHEMA);
}

void ldap_plugin_disconnect(LdapRequestContext *request)
{
    if (request->connection)
        ldap_unbind_ext_s(request->connection, NULL, NULL);
    request->connection = NULL;
}
