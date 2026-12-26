// Terminal colors: named ANSI colors and true-color RGB.
#include "colors.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static const char *const role_names[] = {"prompt", "input", "output", "error"};
static const char *const mode_names[] = {"auto", "always", "never"};
static const struct {
    const char *name;
    const char *sgr;
} named_colors[] = {
    {"default", "39"}, {"black", "30"}, {"red", "31"}, {"green", "32"},
    {"orange", "33"}, {"yellow", "93"}, {"blue", "34"}, {"purple", "35"},
    {"magenta", "35"}, {"cyan", "36"}, {"light-gray", "37"},
    {"dark-gray", "90"}, {"bright-red", "91"}, {"bright-green", "92"},
    {"bright-yellow", "93"}, {"bright-blue", "94"}, {"bright-purple", "95"},
    {"bright-magenta", "95"}, {"bright-cyan", "96"}, {"white", "97"}
};

static bool color_enabled(const AppContext *app, bool error_stream)
{
    if (app->colors.mode == COLOR_NEVER) return false;
    if (app->colors.mode == COLOR_ALWAYS) return true;
    const char *terminal = getenv("TERM");
    return isatty(error_stream ? STDERR_FILENO : STDOUT_FILENO) &&
           (!terminal || strcmp(terminal, "dumb")) && !getenv("NO_COLOR");
}

int aid_color_set(AppContext *app, ColorRole role, const char *value)
{
    if (role < 0 || role >= COLOR_COUNT || !value || strlen(value) >= sizeof(app->colors.value[role]))
        return -1;
    char sequence[32] = "";
    bool recognized = false;
    for (size_t index = 0; index < sizeof(named_colors) / sizeof(named_colors[0]); ++index) {
        if (!strcasecmp(value, named_colors[index].name)) {
            snprintf(sequence, sizeof(sequence), "\033[%sm", named_colors[index].sgr);
            recognized = true;
            break;
        }
    }
    if (!recognized && strlen(value) == 7 && value[0] == '#') {
        for (size_t index = 1; index < 7; ++index)
            if (!isxdigit((unsigned char)value[index])) return -1;
        unsigned long rgb = strtoul(value + 1, NULL, 16);
        snprintf(sequence, sizeof(sequence), "\033[38;2;%lu;%lu;%lum",
                 (rgb >> 16) & 255UL, (rgb >> 8) & 255UL, rgb & 255UL);
        recognized = true;
    }
    if (!recognized) return -1;
    snprintf(app->colors.value[role], sizeof(app->colors.value[role]), "%s", value);
    snprintf(app->colors.sequence[role], sizeof(app->colors.sequence[role]), "%s", sequence);
    return 0;
}

void aid_colors_init(AppContext *app)
{
    app->colors.mode = COLOR_AUTO;
    aid_color_set(app, COLOR_PROMPT, "yellow");
    aid_color_set(app, COLOR_INPUT, "yellow");
    aid_color_set(app, COLOR_OUTPUT, "red");
    aid_color_set(app, COLOR_ERROR, "bright-red");
}

int aid_color_mode_set(AppContext *app, const char *value)
{
    for (size_t index = 0; index < sizeof(mode_names) / sizeof(mode_names[0]); ++index) {
        if (!strcasecmp(mode_names[index], value)) {
            app->colors.mode = (ColorMode)index;
            return 0;
        }
    }
    return -1;
}

int aid_colors_environment(AppContext *app)
{
    static const char *const variable_names[] = {
        "AID_CLIENT_PROMPT_COLOR", "AID_CLIENT_INPUT_COLOR",
        "AID_CLIENT_OUTPUT_COLOR", "AID_CLIENT_ERROR_COLOR"
    };
    for (size_t index = 0; index < COLOR_COUNT; ++index) {
        const char *value = getenv(variable_names[index]);
        if (value && aid_color_set(app, (ColorRole)index, value) != 0) {
            fprintf(stderr, "Invalid color in %s (see --list-colors).\n", variable_names[index]);
            return -1;
        }
    }
    const char *mode = getenv("AID_CLIENT_COLOR");
    if (mode && aid_color_mode_set(app, mode) != 0) {
        fprintf(stderr, "Invalid AID_CLIENT_COLOR (use auto, always or never).\n");
        return -1;
    }
    return 0;
}

const char *aid_color_sequence(const AppContext *app, ColorRole role)
{
    return color_enabled(app, role == COLOR_ERROR) ? app->colors.sequence[role] : "";
}

const char *aid_color_reset(const AppContext *app, bool error_stream)
{
    return color_enabled(app, error_stream) ? "\033[0m" : "";
}

void aid_color_error(AppContext *app, const char *message)
{
    fprintf(stderr, "%s%s%s\n", aid_color_sequence(app, COLOR_ERROR),
            message, aid_color_reset(app, true));
}

void aid_colors_list(void)
{
    puts("Colors (case insensitive):");
    for (size_t index = 0; index < sizeof(named_colors) / sizeof(named_colors[0]); ++index)
        printf("  %s\n", named_colors[index].name);
    puts("  #RRGGBB (24-bit RGB, e.g. #9F4CED)");
}

bool aid_colors_command(AppContext *app, const char *command)
{
    static const char color_usage[] =
        "Usage: /colors [status|list|prompt COLOR|input COLOR|output COLOR|error COLOR|mode auto|always|never]";
    const size_t singular_length = sizeof("/color") - 1;
    if (strncmp(command, "/color", singular_length)) return false;
    const char *arguments = command + singular_length;
    if (*arguments == 's') ++arguments;
    if (*arguments && !isspace((unsigned char)*arguments)) return false;
    while (isspace((unsigned char)*arguments)) ++arguments;
    if (!*arguments || !strcmp(arguments, "status")) {
        printf("Color mode: %s\n", mode_names[app->colors.mode]);
        for (size_t index = 0; index < COLOR_COUNT; ++index)
            printf("  %s: %s%s%s\n", role_names[index],
                   color_enabled(app, false) ? app->colors.sequence[index] : "",
                   app->colors.value[index], aid_color_reset(app, false));
        return true;
    }
    if (!strcmp(arguments, "--help") || !strcmp(arguments, "help")) {
        puts(color_usage);
        puts("Use a named color or #RRGGBB. /color is an alias for /colors.");
        return true;
    }
    if (!strcmp(arguments, "list")) {
        aid_colors_list();
        return true;
    }
    char role[32], value[32], extra[2];
    if (sscanf(arguments, "%31s %31s %1s", role, value, extra) == 2) {
        if (!strcmp(role, "mode") && !aid_color_mode_set(app, value)) return true;
        for (size_t index = 0; index < COLOR_COUNT; ++index) {
            if (!strcmp(role, role_names[index]) &&
                !aid_color_set(app, (ColorRole)index, value)) return true;
        }
    }
    aid_color_error(app, color_usage);
    return true;
}
