/* AID LDAP plugin: privileged, local and read-only in version 0.1.0. */
#include "ldap_plugin.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int initialize_without_host(void **plugin_state)
{
    (void)plugin_state;
    fprintf(stderr, "[LDAP-PLUGIN] requires a daemon with host-aware plugin initialization\n");
    return -1;
}

__attribute__((visibility("default")))
int aid_plugin_initialize_with_host(void **plugin_state, const AIDPluginHost *host)
{
    LdapPluginContext *context = calloc(1, sizeof(*context));
    if (!context) return -1;
    if (ldap_plugin_config_load(context, host)) {
        ldap_plugin_config_free(context);
        free(context);
        return -1;
    }
    *plugin_state = context;
    fprintf(stderr, "[LDAP-PLUGIN] initialized mode=%s, reads only; local UNIX sessions required\n",
            context->config.use_system_ldap ? "system" : "independent");
    return 0;
}

static void shutdown_plugin(void *plugin_state)
{
    LdapPluginContext *context = plugin_state;
    if (!context) return;
    ldap_plugin_config_free(context);
    free(context);
}

static int execute(void *plugin_state, AIDPluginIO *io)
{
    if (!plugin_state || !io || io->struct_size < sizeof(*io) || !io->privileged ||
        !io->input || !io->output || io->output_capacity < 128 ||
        io->input_length > AID_PLUGIN_MAX_INPUT ||
        io->input_length != strlen(io->input))
        return -1;
    LdapPluginContext *context = plugin_state;
    LdapRequestContext request = {.io = io};
    io->output_length = 0;
    io->output[0] = 0;
    const char *input = io->input;
    while (isspace((unsigned char)*input)) ++input;
    char command[32];
    size_t length = strcspn(input, " \t\r\n");
    if (length >= sizeof(command)) {
        ldap_plugin_append(&request, "LDAP: unknown command; see /ldap --help.");
        return -1;
    }
    memcpy(command, input, length);
    command[length] = 0;
    const char *arguments = input + length;
    while (isspace((unsigned char)*arguments)) ++arguments;
    if (!*command || !strcmp(command, "--help") || !strcmp(command, "help")) {
        ldap_plugin_append(&request,
            "LDAP administration (read-only; privileged local UNIX socket)\n"
            "  /ldap status                 Configuration status (no network)\n"
            "  /ldap rootdse                Directory capabilities\n"
            "  /ldap search (LDAP-filter)   Find matching DNs under base\n"
            "  /ldap get DN                 Read selected record attributes\n"
            "  /ldap tree [DN]              List direct children\n"
            "  /ldap schema [name]          Discover schema or look up a name\n"
            "Writes, AI dispatch and schema modifications are not implemented.");
        return 0;
    }
    if (!strcmp(command, "status") && !*arguments) {
        ldap_plugin_append(&request, "LDAP plugin %s\nUSE_SYSTEM_LDAP=%s\nServer: ",
                           LDAP_PLUGIN_VERSION, context->config.use_system_ldap ? "Yes" : "No");
        ldap_plugin_value(&request, context->config.server_uri, strlen(context->config.server_uri));
        ldap_plugin_append(&request, "\nBase: ");
        ldap_plugin_value(&request, context->config.base_dn, strlen(context->config.base_dn));
        ldap_plugin_append(&request,
            "\nVerified TLS required; referrals disabled\nSearch scope: %s\n"
            "Entry limit: %d\nTimeout per operation: %d seconds\n"
            "Read-only; connection tested on demand; AI dispatch disabled.\n",
            context->config.search_scope == LDAP_SCOPE_BASE ? "base" :
            context->config.search_scope == LDAP_SCOPE_ONELEVEL ? "one" : "sub",
            context->config.max_search_results, context->config.timeout_seconds);
        return 0;
    }
    int result = ldap_plugin_query(context, &request, command, arguments);
    ldap_plugin_disconnect(&request);
    return result;
}

static const AIDPluginOperation operations[] = {{
    .name = "ldap", .command = "/ldap",
    .description = "Read-only directory administration; /ldap --help (local UNIX socket)",
    .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED | AID_PLUGIN_LOCAL_ONLY,
    .execute = execute
}};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION, .struct_size = sizeof(AIDPluginDescriptor),
    .name = "ldap", .version = LDAP_PLUGIN_VERSION,
    .description = "Read-only LDAP directory administration with verified TLS",
    .operations = operations, .operation_count = sizeof(operations)/sizeof(operations[0]),
    .initialize = initialize_without_host, .shutdown = shutdown_plugin
};

__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
