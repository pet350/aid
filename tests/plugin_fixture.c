#include "aid_plugin.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef FIXTURE_NAME
#define FIXTURE_NAME "fixture"
#endif
#ifndef FIXTURE_ABI
#define FIXTURE_ABI AID_PLUGIN_ABI_VERSION
#endif
#ifndef FIXTURE_COMMAND
#define FIXTURE_COMMAND "/slow-test"
#endif

static int initialize(void **state)
{
    *state = malloc(1);
    return *state ? 0 : -1;
}

static void shutdown(void *state)
{
    free(state);
}

static int slow_execute(void *state, AIDPluginIO *io)
{
    if (!state) return -1;
    struct timespec delay = {1, 200000000};
    nanosleep(&delay, NULL);
    const char *message = "slow plugin finished";
    io->output_length = strlen(message);
    memcpy(io->output, message, io->output_length + 1);
    return 0;
}

static int invalid_execute(void *state, AIDPluginIO *io)
{
    (void)state;
    io->output_length = io->output_capacity + 1;
    return 0;
}

static const AIDPluginOperation operations[] = {
    {"slow", FIXTURE_COMMAND, "Slow test callback", NULL,
     AID_PLUGIN_USER_CALLABLE, slow_execute},
    {"bad", "/bad-output-test", "Invalid output test", NULL,
     AID_PLUGIN_USER_CALLABLE, invalid_execute}
};

static const AIDPluginDescriptor descriptor = {
    FIXTURE_ABI, sizeof(AIDPluginDescriptor), FIXTURE_NAME, "1",
    "Test fixture", operations, sizeof(operations) / sizeof(operations[0]),
    initialize, shutdown
};

const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
