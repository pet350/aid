/* Optional Open-Meteo weather plugin for AID's native ABI 1. */
#include "weather.h"
#include <ctype.h>
#include <json-c/json_c_version.h>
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

static bool parse_location(WeatherContext *context, const char *input)
{
    input = skip_spaces(input);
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

/* Structured arguments are data, never reconstructed as CLI options.
 * Manual JSON is also safe: independently validate all fields here. */
static bool parse_json_request(WeatherContext *context)
{
    const char *input = skip_spaces(context->io->input);
    size_t length = strlen(input);
    if (length > AID_PLUGIN_MAX_INPUT)
        goto invalid;
    struct json_tokener *parser = json_tokener_new_ex(8);
    if (!parser)
        goto invalid;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *arguments = json_tokener_parse_ex(parser, input, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < length && isspace((unsigned char)input[consumed]))
        ++consumed;
    bool success = json_tokener_get_error(parser) == json_tokener_success &&
                   consumed == length && json_object_is_type(arguments, json_type_object);
    json_tokener_free(parser);
    if (!success) {
        json_object_put(arguments);
        goto invalid;
    }

    context->days = 3;
    bool location_found = false;
    json_object_object_foreach(arguments, name, value) {
        if (!strcmp(name, "location")) {
            if (!json_object_is_type(value, json_type_string))
                goto bad_arguments;
            const char *location = json_object_get_string(value);
            if (!location || strlen(location) != (size_t)json_object_get_string_len(value) ||
                !parse_location(context, location))
                goto bad_arguments;
            location_found = true;
        } else if (!strcmp(name, "metric")) {
            if (!json_object_is_type(value, json_type_boolean))
                goto bad_arguments;
            context->metric = json_object_get_boolean(value);
        } else if (!strcmp(name, "days")) {
            if (!json_object_is_type(value, json_type_int) &&
                !json_object_is_type(value, json_type_double))
                goto bad_arguments;
            double days = json_object_get_double(value);
            if (!isfinite(days) || days < 1 || days > 7 || (double)(int)days != days)
                goto bad_arguments;
            context->days = (unsigned int)days;
        } else if (!strcmp(name, "country")) {
            if (!json_object_is_type(value, json_type_string))
                goto bad_arguments;
            const char *country = json_object_get_string(value);
            if (!country || strlen(country) != 2 || json_object_get_string_len(value) != 2 ||
                !((country[0] >= 'A' && country[0] <= 'Z') || (country[0] >= 'a' && country[0] <= 'z')) ||
                !((country[1] >= 'A' && country[1] <= 'Z') || (country[1] >= 'a' && country[1] <= 'z')))
                goto bad_arguments;
            context->country[0] = (char)toupper((unsigned char)country[0]);
            context->country[1] = (char)toupper((unsigned char)country[1]);
        } else {
            goto bad_arguments;
        }
    }
    if (!location_found)
        goto bad_arguments;
    json_object_put(arguments);
    return true;

bad_arguments:
    json_object_put(arguments);
invalid:
    snprintf(context->error, sizeof(context->error), "Weather: invalid JSON arguments.");
    return false;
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

    return parse_location(context, input);

invalid:
    snprintf(context->error, sizeof(context->error), "Weather: invalid arguments. Try /weather --help.");
    return false;
}

static int weather_execute(void *plugin_state, AIDPluginIO *io)
{
    WeatherContext context = { .settings = plugin_state, .io = io };
    if (!io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->output ||
        !io->output_capacity || !io->input || !plugin_state)
        return -1;
    io->output[0] = '\0';
    io->output_length = 0;

    if (!*skip_spaces(io->input) ||
        strcmp(skip_spaces(io->input), "--help") == 0)
        return weather_append(&context, "%s", usage) ? 0 : -1;

    bool parsed = *skip_spaces(io->input) == '{' ? parse_json_request(&context) : parse_request(&context);
    if (parsed && weather_resolve(&context) &&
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
        .description = "Current conditions and 1-7 day forecast by place, ZIP or coordinates. /weather --help",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"location\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":160,\"description\":\"City, ZIP or latitude,longitude\"},"
            "\"metric\":{\"type\":\"boolean\"},"
            "\"days\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":7},"
            "\"country\":{\"type\":\"string\",\"minLength\":2,\"maxLength\":2,\"description\":\"ISO country code\"}},"
            "\"required\":[\"location\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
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
