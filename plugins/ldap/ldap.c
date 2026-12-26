/* AID LDAP plugin: privileged, read-only; optional legacy UDP reads. */
#include "ldap_plugin.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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
    fprintf(stderr, "[LDAP-PLUGIN] initialized mode=%s, reads only; encrypted UDP=%s\n",
            context->config.use_system_ldap ? "system" : "independent",
            context->config.allow_encrypted_udp ? "enabled (legacy AID1)" : "disabled");
    if (context->config.allow_encrypted_udp)
        fprintf(stderr, "[LDAP-PLUGIN] WARNING: legacy AID1 lacks authentication/replay protection; use only an independently protected network\n");
    return 0;
}

/* The daemon calls this only after checking privilege and the actual UDP
 * listener's encryption. Permit only existing read operations; future write
 * verbs must not inherit this legacy transport exception. */
__attribute__((visibility("default")))
int aid_plugin_allow_encrypted_udp(const void *plugin_state, const char *command,
                                   const char *input)
{
    const LdapPluginContext *context = plugin_state;
    if (!context || !context->config.allow_encrypted_udp || !command ||
        strcmp(command, "/ldap") || !input)
        return 0;
    while (isspace((unsigned char)*input)) ++input;
    size_t length = strcspn(input, " \t\r\n");
    if (!length) return 1;
    static const char *read_commands[] = {
        "help", "--help", "status", "rootdse", "search", "get", "tree", "schema"
    };
    for (size_t index = 0; index < sizeof(read_commands)/sizeof(read_commands[0]); ++index) {
        const char *read_command = read_commands[index];
        if (strlen(read_command) != length || strncmp(input, read_command, length))
            continue;
        if (!strcmp(read_command, "schema")) {
            const char *name = input + length;
            while (isspace((unsigned char)*name)) ++name;
            /* Schema lookup accepts at most one identifier. Reserve potential
             * write subcommands for the future authenticated implementation. */
            if (strlen(name) > 128) return 0;
            for (const unsigned char *character = (const unsigned char *)name;
                 *character; ++character)
                if (!isalnum(*character) && *character != '-' &&
                    *character != '.' && *character != '_') return 0;
            if (!strcasecmp(name, "add") || !strcasecmp(name, "modify") ||
                !strcasecmp(name, "delete") || !strcasecmp(name, "import") ||
                !strcasecmp(name, "rename") || !strcasecmp(name, "confirm")) return 0;
        }
        return 1;
    }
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
            "LDAP administration (read-only; privileged)\n"
            "  /ldap status                 Configuration status (no network)\n"
            "  /ldap rootdse                Directory capabilities\n"
            "  /ldap search (LDAP-filter)   Find matching DNs under base\n"
            "  /ldap get DN                 Read selected record attributes\n"
            "  /ldap tree [DN]              List direct children\n"
            "  /ldap schema [name]          Discover schema or look up a name\n"
            "Transport: local UNIX; encrypted UDP %s (legacy AID1).\n"
            "Writes, AI dispatch and schema modifications are not implemented.",
            context->config.allow_encrypted_udp ? "explicitly enabled" : "disabled");
        return 0;
    }
    if (!strcmp(command, "status") && !*arguments) {
        ldap_plugin_append(&request, "LDAP plugin %s\nUSE_SYSTEM_LDAP=%s\nALLOW_ENCRYPTED_UDP=%s\nServer: ",
                           LDAP_PLUGIN_VERSION, context->config.use_system_ldap ? "Yes" : "No",
                           context->config.allow_encrypted_udp ? "Yes" : "No");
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
    .description = "Read-only directory administration; /ldap --help (UNIX or opt-in encrypted UDP)",
    .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED | AID_PLUGIN_LOCAL_OR_ENCRYPTED_UDP,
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
