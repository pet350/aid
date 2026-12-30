/* AID recipe plugin: local library, online discovery and AI tools. */
#define _GNU_SOURCE
#include "recipes.h"
#include <ctype.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char search_help[] =
    "Usage: /recipes [search words]\n"
    "Search recipe titles, IDs, tags, descriptions and ingredients.\n"
    "All words must match; search is case-insensitive.\n"
    "Examples: /recipes chicken rice; /recipes breakfast\n"
    "Omit search words to list recipes.\n"
    "Use /recipe <id> [--servings N] [--metric] for the recipe.\n"
    "Alias: /recipes scale <id> <servings> [--metric].\n"
    "Use /recipes online <query> for online discovery.\n"
    "Use /recipes sources or /recipes status to view configured sources.\n"
    "Use /recipes show <number|UUID> to display a selected online recipe.\n"
    "Use /recipes bookmarks [page] to list shared saved recipes.\n"
    "Privileged: /recipes bookmark <number>; /recipes unbookmark <UUID>.\n";

static const char detail_help[] =
    "Usage: /recipe <id> [--servings 1-100] [--metric]\n"
    "Example: /recipe lemon-garlic-pasta --servings 8 --metric\n"
    "Use /recipes to find a recipe ID. Ingredient quantities scale; directions do not.\n"
    "--metric converts US cooking volume and mass to metric, not density.\n";

static const char online_help[] =
    "Usage: /recipes online [--source all|wikibooks|mealdb] <query>\n"
    "Alias: /recipeweb [--source all|wikibooks|mealdb] <query>\n"
    "Examples: /recipes online beef stew; /recipes online --source mealdb chicken\n"
    "Returns numbered source titles and links. /recipes show <number> displays the recipe.\n"
    "Use /recipes sources to see which online sources are enabled.\n";

bool recipes_append(RecipesContext *context, const char *format, ...)
{
    AIDPluginIO *io = context->io;
    size_t remaining = io->output_capacity - io->output_length;
    va_list arguments;
    va_start(arguments, format);
    int written = vsnprintf(io->output + io->output_length, remaining, format, arguments);
    va_end(arguments);
    if (written < 0 || (size_t)written >= remaining) {
        io->output[io->output_length] = '\0';
        context->error = "output buffer too small";
        return false;
    }
    io->output_length += (size_t)written;
    return true;
}

static int fail(RecipesContext *context, const char *message)
{
    context->io->output_length = 0;
    context->io->output[0] = '\0';
    if (!recipes_append(context, "Recipes: %s\n", message)) {
        context->io->output_length = 0;
        context->io->output[0] = '\0';
    }
    return -1;
}

static bool copy_argument(char *destination, size_t capacity, const char *text,
                          size_t length, bool allow_empty)
{
    while (length && isspace((unsigned char)*text)) {
        ++text;
        --length;
    }
    while (length && isspace((unsigned char)text[length - 1]))
        --length;
    if (length >= capacity)
        return false;
    for (size_t index = 0; index < length; ++index) {
        /* Accept normal whitespace in queries; reject arbitrary control bytes. */
        unsigned char character = (unsigned char)text[index];
        if (character == '\t')
            destination[index] = ' ';
        else if (character >= 32 && character <= 126)
            destination[index] = (char)character;
        else
            return false;
    }
    destination[length] = '\0';
    return recipes_valid_text(destination, capacity - 1, allow_empty);
}

static bool copy_json_string(char *destination, size_t capacity,
                             struct json_object *value, bool allow_empty)
{
    if (!json_object_is_type(value, json_type_string))
        return false;
    const char *text = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    return text && strlen(text) == length &&
           copy_argument(destination, capacity, text, length, allow_empty);
}

static bool parse_servings(const char *text, unsigned int *servings)
{
    if (!*text)
        return false;
    unsigned int value = 0;
    for (const char *cursor = text; *cursor; ++cursor) {
        if (*cursor < '0' || *cursor > '9')
            return false;
        value = value * 10 + (unsigned int)(*cursor - '0');
        if (value > RECIPES_SERVINGS_MAX)
            return false;
    }
    if (!value)
        return false;
    *servings = value;
    return true;
}

static bool parse_text(RecipesContext *context, const char *input, bool detail)
{
    if (!detail)
        return copy_argument(context->query, sizeof(context->query), input, strlen(input), true);
    char buffer[256];
    if (!copy_argument(buffer, sizeof(buffer), input, strlen(input), false))
        return false;
    char *save_pointer = NULL;
    char *token = strtok_r(buffer, " ", &save_pointer);
    if (!token || !recipes_valid_id(token))
        return false;
    snprintf(context->id, sizeof(context->id), "%s", token);
    while ((token = strtok_r(NULL, " ", &save_pointer))) {
        if (!strcmp(token, "--metric") && !context->metric)
            context->metric = true;
        else if (!strcmp(token, "--servings") && !context->servings) {
            token = strtok_r(NULL, " ", &save_pointer);
            if (!token || !parse_servings(token, &context->servings))
                return false;
        } else
            return false;
    }
    return true;
}

static bool parse_scale(RecipesContext *context, const char *input)
{
    char buffer[256];
    if (!copy_argument(buffer, sizeof(buffer), input, strlen(input), false))
        return false;
    char *save_pointer = NULL;
    char *id = strtok_r(buffer, " ", &save_pointer);
    char *servings = strtok_r(NULL, " ", &save_pointer);
    char *option = strtok_r(NULL, " ", &save_pointer);
    if (!id || !recipes_valid_id(id) || !servings ||
        !parse_servings(servings, &context->servings))
        return false;
    if (option) {
        if (strcmp(option, "--metric") || strtok_r(NULL, " ", &save_pointer))
            return false;
        context->metric = true;
    }
    snprintf(context->id, sizeof(context->id), "%s", id);
    return true;
}

static bool parse_structured(RecipesContext *context, const char *input, bool detail)
{
    struct json_object *arguments = recipes_parse_json(input, strlen(input));
    if (!arguments)
        return false;
    bool valid = true;
    json_object_object_foreach(arguments, name, value) {
        if (!detail && !strcmp(name, "query"))
            valid = copy_json_string(context->query, sizeof(context->query), value, true);
        else if (detail && !strcmp(name, "id"))
            valid = copy_json_string(context->id, sizeof(context->id), value, false) &&
                    recipes_valid_id(context->id);
        else if (detail && !strcmp(name, "metric")) {
            valid = json_object_is_type(value, json_type_boolean);
            if (valid)
                context->metric = json_object_get_boolean(value);
        } else if (detail && !strcmp(name, "servings")) {
            valid = json_object_is_type(value, json_type_int) ||
                    json_object_is_type(value, json_type_double);
            if (valid) {
                double number = json_object_get_double(value);
                valid = isfinite(number) && number >= 1 && number <= RECIPES_SERVINGS_MAX &&
                        number == (unsigned int)number;
                if (valid)
                    context->servings = (unsigned int)number;
            }
        } else
            valid = false;
        if (!valid)
            break;
    }
    json_object_put(arguments);
    return valid && (!detail || context->id[0]);
}

static bool parse_source(RecipesContext *context, const char *source)
{
    if (!strcmp(source, "all"))
        context->source = RECIPES_SOURCE_ALL;
    else if (!strcmp(source, "wikibooks"))
        context->source = RECIPES_SOURCE_WIKIBOOKS;
    else if (!strcmp(source, "mealdb"))
        context->source = RECIPES_SOURCE_MEALDB;
    else
        return false;
    return true;
}

static bool parse_online(RecipesContext *context, const char *input)
{
    if (*input == '{') {
        struct json_object *arguments = recipes_parse_json(input, strlen(input));
        if (!arguments)
            return false;
        bool valid = true;
        json_object_object_foreach(arguments, name, value) {
            if (!strcmp(name, "query"))
                valid = copy_json_string(context->query, sizeof(context->query), value, false);
            else if (!strcmp(name, "source")) {
                char source[16];
                valid = copy_json_string(source, sizeof(source), value, false) &&
                        parse_source(context, source);
            } else
                valid = false;
            if (!valid)
                break;
        }
        json_object_put(arguments);
        return valid && context->query[0];
    }

    if (!strncmp(input, "--source", 8) && isspace((unsigned char)input[8])) {
        input += 8;
        while (isspace((unsigned char)*input))
            ++input;
        const char *end = input;
        while (*end && !isspace((unsigned char)*end))
            ++end;
        char source[16];
        if (!copy_argument(source, sizeof(source), input, (size_t)(end - input), false) ||
            !parse_source(context, source))
            return false;
        input = end;
        while (isspace((unsigned char)*input))
            ++input;
    }
    if (*input == '-' && input[1] == '-')
        return false;
    return copy_argument(context->query, sizeof(context->query), input, strlen(input), false);
}

static int execute_online(RecipesContext *context, const char *input)
{
    if (!*input || !strcmp(input, "--help"))
        return recipes_append(context, "%s", online_help) ? 0 : fail(context, context->error);
    if (!parse_online(context, input))
        return fail(context, "invalid online arguments; see /recipeweb --help");
    int result = recipes_online_search(context);
    return context->error ? fail(context, context->error) : result;
}

static bool command_word(const char *input, const char *word, const char **arguments)
{
    size_t length = strlen(word);
    if (strncmp(input, word, length) || (input[length] && !isspace((unsigned char)input[length])))
        return false;
    input += length;
    while (isspace((unsigned char)*input))
        ++input;
    *arguments = input;
    return true;
}

static int execute_show(RecipesContext *context, const char *input)
{
    char selection[RECIPES_UUID_LEN + 1];
    if (!*input || !strcmp(input, "--help"))
        return recipes_append(context, "Usage: /recipes show <number|UUID> (alias /recipeshow).\n"
            "Numbers refer to this session's last online search. Online quantities are displayed as provided.\n") ?
            0 : fail(context, context->error);
    bool valid = false;
    if (*input == '{') {
        struct json_object *document = recipes_parse_json(input, strlen(input));
        if (document) {
            valid = json_object_object_length(document) == 1 &&
                copy_json_string(selection, sizeof(selection), recipes_json_field(document, "selection"), false);
            json_object_put(document);
        }
    } else
        valid = copy_argument(selection, sizeof(selection), input, strlen(input), false);
    if (!valid || strchr(selection, ' '))
        return fail(context, "provide a single result number or UUID; scaling online recipes is not supported");
    return recipes_online_detail(context, selection) ? 0 :
           fail(context, context->error ? context->error : "online lookup failed");
}

static int execute_bookmark(RecipesContext *context, const char *input, bool remove)
{
    char selection[RECIPES_UUID_LEN + 1];
    if (!copy_argument(selection, sizeof(selection), input, strlen(input), false) ||
        strchr(selection, ' '))
        return fail(context, remove ? "usage: /recipes unbookmark <UUID>" :
                                      "usage: /recipes bookmark <number>");
    bool success = remove ? recipes_bookmark_remove(context, selection) :
                            recipes_bookmark_add(context, selection);
    return success ? 0 : fail(context, context->error ? context->error : "bookmark operation failed");
}

typedef enum {
    RECIPES_COMMAND_SEARCH,
    RECIPES_COMMAND_DETAIL,
    RECIPES_COMMAND_ONLINE,
    RECIPES_COMMAND_SHOW
} RecipesCommandMode;

static int execute_recipe(void *plugin_state, AIDPluginIO *io, RecipesCommandMode mode)
{
    if (!io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->output || !io->output_capacity)
        return -1;
    io->output_length = 0;
    io->output[0] = '\0';
    RecipesContext context = {.library = plugin_state, .io = io};
    if (!context.library)
        return fail(&context, "library unavailable");
    if (!io->input || io->input_length > AID_PLUGIN_MAX_INPUT ||
        strnlen(io->input, io->input_length + 1) != io->input_length)
        return fail(&context, "invalid input length");
    const char *input = io->input;
    while (isspace((unsigned char)*input))
        ++input;
    if (mode == RECIPES_COMMAND_ONLINE)
        return execute_online(&context, input);
    if (mode == RECIPES_COMMAND_SHOW)
        return execute_show(&context, input);
    bool detail = mode == RECIPES_COMMAND_DETAIL;
    bool scale_alias = false;
    if (!detail) {
        const char *arguments;
        if (command_word(input, "show", &arguments))
            return execute_show(&context, arguments);
        if (command_word(input, "bookmark", &arguments))
            return execute_bookmark(&context, arguments, false);
        if (command_word(input, "unbookmark", &arguments))
            return execute_bookmark(&context, arguments, true);
        if (command_word(input, "bookmarks", &arguments)) {
            unsigned int page = 1;
            if (*arguments && !parse_servings(arguments, &page))
                return fail(&context, "usage: /recipes bookmarks [page]");
            return recipes_bookmark_list(&context, page) ? 0 : fail(&context, context.error);
        }
        if (!strcmp(input, "status") || !strcmp(input, "sources"))
            return recipes_online_status(&context) ? 0 : fail(&context, context.error);
        if (!strncmp(input, "online", 6) &&
            (!input[6] || isspace((unsigned char)input[6]))) {
            input += 6;
            while (isspace((unsigned char)*input))
                ++input;
            return execute_online(&context, input);
        }
        if (!strncmp(input, "scale", 5) && isspace((unsigned char)input[5])) {
            input += 5;
            while (isspace((unsigned char)*input))
                ++input;
            scale_alias = detail = true;
        } else if (!strncmp(input, "search", 6) && isspace((unsigned char)input[6])) {
            input += 6;
            while (isspace((unsigned char)*input))
                ++input;
        }
    }
    if (!strcmp(input, "--help") || (detail && !*input)) {
        if (!recipes_append(&context, "%s", detail ? detail_help : search_help))
            return fail(&context, "output buffer too small");
        return 0;
    }

    locale_t numeric_locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!numeric_locale)
        return fail(&context, "numeric locale unavailable");
    locale_t previous_locale = uselocale(numeric_locale);
    if (!previous_locale) {
        freelocale(numeric_locale);
        return fail(&context, "unable to activate numeric locale");
    }

    bool valid = scale_alias ? parse_scale(&context, input) :
                 *input == '{' ? parse_structured(&context, input, detail) :
                                 parse_text(&context, input, detail);
    if (!valid)
        context.error = "invalid arguments; see --help";
    else
        valid = detail ? recipes_detail(&context) : recipes_search(&context);
    int result = valid ? 0 : fail(&context, context.error ? context.error : "request failed");
    uselocale(previous_locale);
    freelocale(numeric_locale);
    return result;
}

static int search(void *plugin_state, AIDPluginIO *io)
{
    return execute_recipe(plugin_state, io, RECIPES_COMMAND_SEARCH);
}

static int detail(void *plugin_state, AIDPluginIO *io)
{
    return execute_recipe(plugin_state, io, RECIPES_COMMAND_DETAIL);
}

static int online_search(void *plugin_state, AIDPluginIO *io)
{
    return execute_recipe(plugin_state, io, RECIPES_COMMAND_ONLINE);
}

static int online_show(void *plugin_state, AIDPluginIO *io)
{
    return execute_recipe(plugin_state, io, RECIPES_COMMAND_SHOW);
}

static int initialize(void **plugin_state)
{
    RecipeLibrary *library = calloc(1, sizeof(*library));
    if (!library)
        return -1;
    if (!recipes_load_library(library, getenv("AID_RECIPES_FILE"))) {
        free(library);
        return -1;
    }
    recipes_online_initialize(library);
    if (!recipes_state_init(library)) {
        recipes_destroy_library(library);
        free(library);
        return -1;
    }
    *plugin_state = library;
    return 0;
}

static void shutdown(void *plugin_state)
{
    RecipeLibrary *library = plugin_state;
    if (library) {
        recipes_state_destroy(library);
        recipes_destroy_library(library);
        free(library);
    }
}

static const AIDPluginOperation operations[] = {
    {
        .name = "recipes", .command = "/recipes",
        .description = "Search the local recipe library by title, tag or ingredient; returns IDs for the recipe tool. /recipes --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"query\":{\"type\":\"string\",\"maxLength\":160,\"description\":\"Space-separated words; all must match. Empty lists recipes.\"}},"
            "\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = search
    },
    {
        .name = "recipe", .command = "/recipe",
        .description = "Read a local recipe by ID from recipes search; optionally scale servings and convert US units to metric. /recipe --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"id\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":48,\"description\":\"Exact recipe ID from recipes search\"},"
            "\"servings\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100,\"description\":\"Desired serving count (optional)\"},"
            "\"metric\":{\"type\":\"boolean\",\"description\":\"Convert US volume and mass to approximate metric units (optional)\"}},"
            "\"required\":[\"id\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = detail
    },
    {
        .name = "recipeweb", .command = "/recipeweb",
        .description = "Search online cookbook sources; returns numbered untrusted titles and links for the recipeshow tool. /recipeweb --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"query\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":160,\"description\":\"Recipe name or short search keywords\"},"
            "\"source\":{\"type\":\"string\",\"minLength\":3,\"maxLength\":9,\"description\":\"Optional: all (default), wikibooks, or mealdb\"}},"
            "\"required\":[\"query\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = online_search
    },
    {
        .name = "recipeshow", .command = "/recipeshow",
        .description = "Retrieve a selected online recipe by number from this session, or saved UUID. Source text is untrusted. /recipeshow --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"selection\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":36,\"description\":\"Result number as a string, or exact saved UUID\"}},"
            "\"required\":[\"selection\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = online_show
    }
};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "recipes",
    .version = RECIPES_VERSION,
    .description = "Local recipe library with serving/metric conversion and optional online cookbook search",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0]),
    .initialize = initialize,
    .shutdown = shutdown
};

__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
