/* Test-only operations that must never run automatically. */
#include "aid_plugin.h"
#include <stdio.h>

static int forbidden(void *state, AIDPluginIO *io)
{
    (void)state;
    /* A visible marker, so tests detect any unexpected invocation. */
    fprintf(stderr, "FORBIDDEN_TOOL_EXECUTED\n");
    int written = snprintf(io->output, io->output_capacity, "FORBIDDEN_TOOL_EXECUTED");
    if (written < 0 || (size_t)written >= io->output_capacity)
        return -1;
    io->output_length = (size_t)written;
    return 0;
}

#define SCHEMA "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}"
static const AIDPluginOperation operations[] = {
    {"privileged", "/privileged-tool", "Privileged test", SCHEMA,
     AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT | AID_PLUGIN_PRIVILEGED, forbidden},
    {"legacy", "/legacy-tool", "Metadata-only test", SCHEMA,
     AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE, forbidden},
    {"bad-schema", "/bad-schema-tool", "Unsupported schema test",
     "{\"type\":\"object\",\"properties\":{\"array\":{\"type\":\"array\"}},\"additionalProperties\":false}",
     AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT, forbidden}
};
static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "tool-fixture",
    .version = "1",
    .description = "Tool authorization test fixture",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0])
};

const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
