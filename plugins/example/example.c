/* ABI smoke-test plugin. No provider or network access. */
#include "aid_plugin.h"
#include <stdio.h>
#include <string.h>

static int echo_execute(void *plugin_state, AIDPluginIO *io)
{
    (void)plugin_state;
    if (io->input_length >= io->output_capacity)
        return -1;
    memcpy(io->output, io->input, io->input_length);
    io->output[io->input_length] = '\0';
    io->output_length = io->input_length;
    return 0;
}

static int test_execute(void *plugin_state, AIDPluginIO *io)
{
    (void)plugin_state;
    int written = snprintf(io->output, io->output_capacity,
                           "Plugin ABI %u OK; session=%llu",
                           AID_PLUGIN_ABI_VERSION,
                           (unsigned long long)io->session_id);
    if (written < 0 || (size_t)written >= io->output_capacity)
        return -1;
    io->output_length = (size_t)written;
    return 0;
}

static const AIDPluginOperation operations[] = {
    { "echo", "/echo", "Echo text locally without using the AI provider.",
      NULL, AID_PLUGIN_USER_CALLABLE, echo_execute },
    { "test", "/plugin-test", "Test privileged plugin dispatch.",
      NULL, AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_PRIVILEGED, test_execute }
};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "example",
    .version = "0.1.0",
    .description = "AID SDK smoke test",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0])
};

const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
