/* Provider-independent online search, immutable startup configuration.
 * Each invocation uses its existing session worker and private request state. */
#include "recipes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool env_boolean(const char *name, bool fallback)
{
    const char *value = getenv(name);
    if (!value || !*value)
        return fallback;
    if (!strcasecmp(value, "true") || !strcmp(value, "1") || !strcasecmp(value, "yes"))
        return true;
    if (strcasecmp(value, "false") && strcmp(value, "0") && strcasecmp(value, "no"))
        fprintf(stderr, "[RECIPES] invalid boolean for %s; disabled\n", name);
    return false;
}

static bool valid_key(const char *key)
{
    if (!key || !*key || strlen(key) > RECIPES_KEY_MAX)
        return false;
    for (const char *cursor = key; *cursor; ++cursor)
        if (!(*cursor >= 'a' && *cursor <= 'z') &&
            !(*cursor >= 'A' && *cursor <= 'Z') &&
            !(*cursor >= '0' && *cursor <= '9') &&
            *cursor != '-' && *cursor != '_')
            return false;
    return true;
}

void recipes_online_initialize(RecipeLibrary *library)
{
    RecipesOnlineSettings *settings = &library->online;
    settings->enabled = env_boolean("AID_RECIPES_ONLINE", false);
    settings->wikibooks_enabled = env_boolean("AID_RECIPES_WIKIBOOKS", true);
    settings->debug = env_boolean("AID_RECIPES_DEBUG", false);
    const char *key = getenv("AID_RECIPES_MEALDB_KEY");
    if (key && *key) {
        if (valid_key(key))
            snprintf(settings->mealdb_key, sizeof(settings->mealdb_key), "%s", key);
        else
            fprintf(stderr, "[RECIPES] invalid TheMealDB key format; source disabled\n");
    }
#ifdef AID_RECIPES_TEST
    const char *port = getenv("AID_RECIPES_TEST_PORT");
    if (port && *port) {
        char *end = NULL;
        unsigned long value = strtoul(port, &end, 10);
        if (end && !*end && value > 0 && value <= 65535)
            settings->test_port = (unsigned int)value;
    }
#endif
}

struct json_object *recipes_json_field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

/* The existing client-facing recipe format uses ASCII. Reject control bytes,
 * embedded NULs and long titles; replace non-ASCII sequences visibly. */
bool recipes_online_title(struct json_object *value, char *title, size_t capacity)
{
    if (!json_object_is_type(value, json_type_string))
        return false;
    const char *source = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    if (!source || !length || length >= capacity || strlen(source) != length)
        return false;
    size_t written = 0;
    for (size_t index = 0; index < length; ++index) {
        unsigned char byte = (unsigned char)source[index];
        if (byte < 32 || byte == 127)
            return false;
        if (byte < 127)
            title[written++] = (char)byte;
        else if ((byte & 0xc0) != 0x80)
            title[written++] = '?';
    }
    title[written] = '\0';
    return recipes_valid_text(title, capacity - 1, false);
}

bool recipes_online_status(RecipesContext *context)
{
    const RecipesOnlineSettings *settings = &context->library->online;
    return recipes_append(context,
        "Recipes sources\n"
        "Local library: enabled (%zu entries)\n"
        "Online search: %s\n"
        "Wikibooks Cookbook: %s (no key required)\n"
        "TheMealDB: %s\n"
        "Shared bookmarks: %s\n"
        "Use /recipes online [--source wikibooks|mealdb|all] <query>.\n",
        context->library->count, settings->enabled ? "enabled" : "disabled",
        settings->enabled && settings->wikibooks_enabled ? "enabled" : "disabled",
        !settings->mealdb_key[0] ? "disabled (key not configured)" :
        !settings->enabled ? "disabled" : !strcmp(settings->mealdb_key, "1") ?
        "enabled (development key)" : "enabled (configured key)",
        context->library->state.directory_fd >= 0 ? "enabled" : "disabled");
}

typedef struct {
    const char *name;
    RecipesSource source;
    bool enabled;
    int (*search)(RecipesContext *context);
} RecipesProvider;

int recipes_online_search(RecipesContext *context)
{
    const RecipesOnlineSettings *settings = &context->library->online;
    recipes_cache_clear(context);
    if (!settings->enabled) {
        context->error = "online search disabled; set AID_RECIPES_ONLINE=true and restart";
        return -1;
    }

    const RecipesProvider providers[] = {
        {"Wikibooks Cookbook", RECIPES_SOURCE_WIKIBOOKS,
         settings->wikibooks_enabled, recipes_wikibooks_search},
        {"TheMealDB", RECIPES_SOURCE_MEALDB,
         settings->mealdb_key[0] != '\0', recipes_mealdb_search}
    };
    if (!recipes_append(context, "Online recipe discovery (source titles and links; not verified recipe details)\n"))
        return -1;
    size_t attempted = 0, successful = 0;
    for (size_t index = 0; index < sizeof(providers) / sizeof(providers[0]); ++index) {
        const RecipesProvider *provider = &providers[index];
        if (context->source != RECIPES_SOURCE_ALL && context->source != provider->source)
            continue;
        if (!provider->enabled) {
            if (!recipes_append(context, "%s: disabled or not configured\n", provider->name))
                return -1;
            continue;
        }
        ++attempted;
        if (!recipes_append(context, "%s:\n", provider->name))
            return -1;
        int matches = provider->search(context);
        if (context->error)
            return -1;
        if (matches < 0) {
            if (!recipes_append(context, "  Search failed: %s\n", context->online_error))
                return -1;
        } else {
            ++successful;
            if (!matches && !recipes_append(context, "  No matching results.\n"))
                return -1;
        }
    }
    if (!attempted) {
        if (!recipes_append(context, "No selected online sources enabled; check /recipes sources.\n"))
            return -1;
    } else if (!successful) {
        if (!recipes_append(context, "All attempted sources failed; no online results available.\n"))
            return -1;
    } else if (successful < attempted) {
        if (!recipes_append(context, "Partial results: one or more sources failed.\n"))
            return -1;
    }
    if (successful && context->results.count) {
        if (!recipes_append(context, "Use /recipes show <number> or /recipes bookmark <number>.\n"))
            return -1;
        recipes_cache_store(context);
    }
    return successful ? 0 : -1;
}
