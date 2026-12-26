/* Public tool keeps the provider tool loop active even when LDAP is hidden. */
#include "aid_plugin.h"
#include <stdio.h>

static int public_read(void *state, AIDPluginIO *io)
{
    (void)state;
    int count = snprintf(io->output, io->output_capacity, "public test result");
    if (count < 0 || (size_t)count >= io->output_capacity) return -1;
    io->output_length = (size_t)count;
    return 0;
}
#define SCHEMA "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"
static const AIDPluginOperation operations[] = {
    {"public", "/public_read", "Public test read", SCHEMA,
     AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT, public_read},
    {"no_policy", "/no_policy", "Restricted read without policy", SCHEMA,
     AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT | AID_PLUGIN_PRIVILEGED |
     AID_PLUGIN_LOCAL_ONLY | AID_PLUGIN_AI_RESTRICTED_READ, public_read}
};
static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION, .struct_size = sizeof(AIDPluginDescriptor),
    .name = "ldap-ai-fixture", .version = "1", .description = "Authorization fixture",
    .operations = operations, .operation_count = sizeof(operations) / sizeof(operations[0])
};
const AIDPluginDescriptor *aid_plugin_get_descriptor(void) { return &descriptor; }
