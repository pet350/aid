/* Optional Open-Meteo weather plugin for AID's native ABI 1. */
#include "weather.h"
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char usage[] =
    "Usage: /weather [--metric|--imperial] [--days 1-7] [--country XX] <location>\n"
    "Examples: /weather Weston, West Virginia\n"
    "          /weather 26452\n"
    "          /weather --metric --days 5 39.04,-80.47\n"
    "Default: Fahrenheit, mph, 3 days. Five-digit ZIPs default to US.\n";

bool weather_append(WeatherContext *context, const char *format, ...)
{
    AIDPluginIO *io = context->io;
    size_t remaining = io->output_capacity - io->output_length;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(io->output + io->output_length, remaining, format, arguments);
    va_end(arguments);
    if (written < 0 || (size_t)written >= remaining) {
        snprintf(context->error, sizeof(context->error), "Weather: output buffer too small.");
        io->output[io->output_length] = '\0';
        return false;
    }
    io->output_length += (size_t)written;
    return true;
}

static const char *skip_spaces(const char *input)
{
    while (isspace((unsigned char)*input))
        ++input;
    return input;
}

static bool token_is(const char *input, const char *token)
{
    size_t length = strlen(token);
    return strncmp(input, token, length) == 0 &&
           (!input[length] || isspace((unsigned char)input[length]));
}

static bool parse_request(WeatherContext *context)
{
    const char *input = skip_spaces(context->io->input);
    context->days = 3;
    while (strncmp(input, "--", 2) == 0) {
        if (token_is(input, "--metric")) {
            context->metric = true;
            input = skip_spaces(input + 8);
        } else if (token_is(input, "--imperial")) {
            context->metric = false;
            input = skip_spaces(input + 10);
        } else if (token_is(input, "--days")) {
            input = skip_spaces(input + 6);
            if (*input < '1' || *input > '7' ||
                (input[1] && !isspace((unsigned char)input[1])))
                goto invalid;
            context->days = (unsigned int)(*input - '0');
            input = skip_spaces(input + 1);
        } else if (token_is(input, "--country")) {
            input = skip_spaces(input + 9);
            if (!isalpha((unsigned char)input[0]) ||
                !isalpha((unsigned char)input[1]) ||
                (input[2] && !isspace((unsigned char)input[2])))
                goto invalid;
            context->country[0] = (char)toupper((unsigned char)input[0]);
            context->country[1] = (char)toupper((unsigned char)input[1]);
            input = skip_spaces(input + 2);
        } else {
            goto invalid;
        }
    }

    size_t length = strlen(input);
    while (length && isspace((unsigned char)input[length - 1]))
        --length;
    if (!length || length > WEATHER_LOCATION_MAX)
        goto invalid;
    for (size_t index = 0; index < length; ++index) {
        if (iscntrl((unsigned char)input[index]))
            goto invalid;
    }
    memcpy(context->location, input, length);
    context->location[length] = '\0';
    return true;

invalid:
    snprintf(context->error, sizeof(context->error), "Weather: invalid arguments. Try /weather --help.");
    return false;
}

static int weather_execute(void *plugin_state, AIDPluginIO *io)
{
    WeatherContext context = { .settings = plugin_state, .io = io };
    if (!io || io->struct_size < sizeof(*io) || !io->output ||
        !io->output_capacity || !io->input || !plugin_state)
        return -1;
    io->output[0] = '\0';
    io->output_length = 0;

    if (!*skip_spaces(io->input) ||
        strcmp(skip_spaces(io->input), "--help") == 0)
        return weather_append(&context, "%s", usage) ? 0 : -1;

    if (parse_request(&context) && weather_resolve(&context) &&
        weather_forecast(&context))
        return 0;

    /* Ambiguity may already have produced a useful candidate list. */
    if (!io->output_length || context.error[0]) {
        io->output_length = 0;
        io->output[0] = '\0';
        weather_append(&context, "%s", context.error[0] ? context.error :
                       "Weather: response could not be formatted.");
    }
    return -1;
}

static int weather_initialize(void **plugin_state)
{
    WeatherSettings *settings = calloc(1, sizeof(*settings));
    if (!settings)
        return -1;
    const char *debug = getenv("AID_WEATHER_DEBUG");
    settings->debug = debug && strcmp(debug, "1") == 0;
#ifdef AID_WEATHER_TEST
    const char *port = getenv("AID_WEATHER_TEST_PORT");
    if (port) {
        char *end = NULL;
        unsigned long number = strtoul(port, &end, 10);
        if (!*port || *end || number == 0 || number > 65535) {
            free(settings);
            return -1;
        }
        settings->test_port = (unsigned int)number;
    }
#endif
    *plugin_state = settings;
    return 0;
}

static const AIDPluginOperation operations[] = {
    {
        .name = "weather",
        .command = "/weather",
        .description = "Current conditions and forecast by place, ZIP or coordinates. /weather --help",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"location\":{\"type\":\"string\",\"description\":\"City, ZIP or latitude,longitude\"},"
            "\"metric\":{\"type\":\"boolean\"},"
            "\"days\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":7},"
            "\"country\":{\"type\":\"string\",\"description\":\"ISO country code\"}},"
            "\"required\":[\"location\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE,
        .execute = weather_execute
    }
};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "weather",
    .version = WEATHER_VERSION,
    .description = "Open-Meteo current conditions and forecast",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0]),
    .initialize = weather_initialize,
    .shutdown = free
};

__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
