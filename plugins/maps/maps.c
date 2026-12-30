/* AID optional native route-planning plugin. */
#include "maps.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char usage[] =
    "Usage: /maps [--metric|--imperial] [--drive|--walk|--bike] <origin> to <destination>\n"
    "Examples: /maps Weston, WV to Rosendale, NY\n"
    "          /maps --metric --bike 39.04,-80.47 to 39.10,-80.45\n"
    "Default: driving, miles. Coordinates are latitude,longitude.\n"
    "Use public places or non-personal coordinates; queries go to HeiGIT.\n"
    "Route times are estimates, not live traffic.\n";

bool maps_append(MapsContext *context, const char *format, ...)
{
    AIDPluginIO *io = context->io;
    size_t remaining = io->output_capacity - io->output_length;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(io->output + io->output_length, remaining, format, arguments);
    va_end(arguments);
    if (written < 0 || (size_t)written >= remaining) {
        io->output[io->output_length] = '\0';
        snprintf(context->error, sizeof(context->error), "Maps: output buffer too small.");
        return false;
    }
    io->output_length += (size_t)written;
    return true;
}

static const char *skip_spaces(const char *input)
{
    while (*input && isspace((unsigned char)*input))
        ++input;
    return input;
}

static bool copy_place(char *destination, const char *input, size_t length)
{
    while (length && isspace((unsigned char)*input)) {
        ++input;
        --length;
    }
    while (length && isspace((unsigned char)input[length - 1]))
        --length;
    if (!length || length > MAPS_PLACE_MAX)
        return false;
    for (size_t index = 0; index < length; ++index)
        if (iscntrl((unsigned char)input[index]))
            return false;
    memcpy(destination, input, length);
    destination[length] = '\0';
    return true;
}

static bool set_profile(MapsContext *context, const char *mode)
{
    const char *profile = NULL;
    if (!strcmp(mode, "drive"))
        profile = "driving-car";
    else if (!strcmp(mode, "walk"))
        profile = "foot-walking";
    else if (!strcmp(mode, "bike"))
        profile = "cycling-regular";
    if (!profile)
        return false;
    snprintf(context->profile, sizeof(context->profile), "%s", profile);
    return true;
}

static bool parse_text(MapsContext *context, const char *input)
{
    while (!strncmp(input, "--", 2)) {
        const char *end = input;
        while (*end && !isspace((unsigned char)*end))
            ++end;
        size_t length = (size_t)(end - input);
        if (length == 8 && !strncmp(input, "--metric", length))
            context->metric = true;
        else if (length == 10 && !strncmp(input, "--imperial", length))
            context->metric = false;
        else {
            char mode[8];
            if (length <= 2 || length - 2 >= sizeof(mode))
                return false;
            memcpy(mode, input + 2, length - 2);
            mode[length - 2] = '\0';
            if (!set_profile(context, mode))
                return false;
        }
        input = skip_spaces(end);
    }

    const char *separator = strstr(input, " to ");
    if (!separator || strstr(separator + 4, " to "))
        return false;
    return copy_place(context->origin, input, (size_t)(separator - input)) &&
           copy_place(context->destination, separator + 4, strlen(separator + 4));
}

static bool parse_structured(MapsContext *context, const char *input)
{
    struct json_object *arguments = maps_parse_json(input, strlen(input));
    if (!arguments)
        return false;
    bool success = true;
    json_object_object_foreach(arguments, name, value) {
        if (!strcmp(name, "metric")) {
            if (!json_object_is_type(value, json_type_boolean)) {
                success = false;
                break;
            }
            context->metric = json_object_get_boolean(value);
        } else if (!strcmp(name, "origin") || !strcmp(name, "destination") ||
                   !strcmp(name, "mode")) {
            if (!json_object_is_type(value, json_type_string)) {
                success = false;
                break;
            }
            const char *text = json_object_get_string(value);
            size_t length = (size_t)json_object_get_string_len(value);
            if (!text || strlen(text) != length) {
                success = false;
                break;
            }
            if (!strcmp(name, "mode"))
                success = set_profile(context, text);
            else
                success = copy_place(!strcmp(name, "origin") ?
                                     context->origin : context->destination, text, length);
            if (!success)
                break;
        } else {
            success = false;
            break;
        }
    }
    json_object_put(arguments);
    return success && context->origin[0] && context->destination[0];
}

static int maps_execute(void *plugin_state, AIDPluginIO *io)
{
    if (!plugin_state || !io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->input ||
        !io->output || !io->output_capacity)
        return -1;
    io->output_length = 0;
    io->output[0] = '\0';
    MapsContext context = { .settings = plugin_state, .io = io };
    set_profile(&context, "drive");

    const char *input = skip_spaces(io->input);
    if (!*input || !strcmp(input, "--help"))
        return maps_append(&context, "%s", usage) ? 0 : -1;
    if (io->input_length > AID_PLUGIN_MAX_INPUT ||
        strlen(io->input) != io->input_length ||
        !(*input == '{' ? parse_structured(&context, input) : parse_text(&context, input))) {
        maps_append(&context, "Maps: invalid arguments. Try /maps --help.");
        return -1;
    }
    if (!context.settings->api_key[0]) {
        maps_append(&context, "Maps: configure AID_MAPS_API_KEY on the daemon and restart.");
        return -1;
    }
    if (maps_resolve(&context, context.origin, &context.start) &&
        maps_resolve(&context, context.destination, &context.end) &&
        maps_route(&context))
        return 0;

    if (context.error[0] || !io->output_length) {
        io->output_length = 0;
        io->output[0] = '\0';
        maps_append(&context, "%s", context.error[0] ? context.error : "Maps: no route available.");
    }
    return -1;
}

static int maps_initialize(void **plugin_state)
{
    MapsSettings *settings = calloc(1, sizeof(*settings));
    if (!settings)
        return -1;
    const char *api_key = getenv("AID_MAPS_API_KEY");
    if (api_key && *api_key) {
        size_t length = strlen(api_key);
        if (length > MAPS_KEY_MAX)
            goto invalid;
        for (size_t index = 0; index < length; ++index)
            if ((unsigned char)api_key[index] <= 32 || (unsigned char)api_key[index] >= 127)
                goto invalid;
        memcpy(settings->api_key, api_key, length + 1);
    }
    const char *debug = getenv("AID_MAPS_DEBUG");
    settings->debug = debug && !strcmp(debug, "1");
#ifdef AID_MAPS_TEST
    const char *port = getenv("AID_MAPS_TEST_PORT");
    if (port) {
        char *end = NULL;
        unsigned long number = strtoul(port, &end, 10);
        if (!*port || *end || !number || number > 65535)
            goto invalid;
        settings->test_port = (unsigned int)number;
    }
#endif
    *plugin_state = settings;
    return 0;

invalid:
    free(settings);
    return -1;
}

static const AIDPluginOperation operations[] = {
    {
        .name = "maps",
        .command = "/maps",
        .description = "Route distance, estimated duration and directions between public places or non-personal coordinates. /maps --help",
        .parameters_json =
            "{\"type\":\"object\",\"properties\":{"
            "\"origin\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":200,\"description\":\"Public place or non-personal latitude,longitude\"},"
            "\"destination\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":200,\"description\":\"Public place or non-personal latitude,longitude\"},"
            "\"mode\":{\"type\":\"string\",\"minLength\":4,\"maxLength\":5,\"description\":\"drive, walk or bike; default drive\"},"
            "\"metric\":{\"type\":\"boolean\"}},"
            "\"required\":[\"origin\",\"destination\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = maps_execute
    }
};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "maps",
    .version = MAPS_VERSION,
    .description = "HeiGIT route planning and geocoding",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0]),
    .initialize = maps_initialize,
    .shutdown = free
};

__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
