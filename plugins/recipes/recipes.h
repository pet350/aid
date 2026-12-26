/* AID optional recipe library and online discovery, native ABI 1. */
#ifndef AID_RECIPES_H
#define AID_RECIPES_H

#include "aid_plugin.h"
#include <stdbool.h>
#include <stddef.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <json-c/json.h>

#define RECIPES_VERSION "0.3.0"
#define RECIPES_FILE_MAX (256u * 1024u)
#define RECIPES_COUNT_MAX 128u
#define RECIPES_ID_MAX 48u
#define RECIPES_QUERY_MAX 160u
#define RECIPES_TAGS_MAX 8u
#define RECIPES_INGREDIENTS_MAX 24u
#define RECIPES_STEPS_MAX 12u
#define RECIPES_SERVINGS_MAX 100u
#define RECIPES_SEARCH_MAX 12u
#define RECIPES_ONLINE_MAX 5u
#define RECIPES_KEY_MAX 128u
#define RECIPES_HTTP_MAX (256u * 1024u)
#define RECIPES_RESULT_MAX (2u * RECIPES_ONLINE_MAX)
#define RECIPES_CACHE_MAX 64u
#define RECIPES_CACHE_TTL 1800u
#define RECIPES_BOOKMARK_MAX 64u
#define RECIPES_BOOKMARK_PAGE 20u
#define RECIPES_UUID_LEN 36u
#define RECIPES_REMOTE_ID_MAX 20u

typedef enum {
    RECIPES_SOURCE_ALL,
    RECIPES_SOURCE_WIKIBOOKS,
    RECIPES_SOURCE_MEALDB
} RecipesSource;

typedef struct {
    RecipesSource source;
    char id[RECIPES_REMOTE_ID_MAX + 1];
    char title[161];
} RecipesResult;

typedef struct {
    uint64_t session_id;
    time_t updated;
    size_t count;
    RecipesResult entries[RECIPES_RESULT_MAX];
} RecipesSessionResults;

typedef struct {
    char uuid[RECIPES_UUID_LEN + 1];
    RecipesResult result;
} RecipesBookmark;

typedef struct {
    pthread_mutex_t mutex;
    RecipesSessionResults sessions[RECIPES_CACHE_MAX];
    RecipesBookmark bookmarks[RECIPES_BOOKMARK_MAX];
    size_t bookmark_count;
    int directory_fd;
    char filename[128];
} RecipesState;

typedef struct {
    bool enabled;
    bool wikibooks_enabled;
    char mealdb_key[RECIPES_KEY_MAX + 1];
    bool debug;
#ifdef AID_RECIPES_TEST
    unsigned int test_port;
#endif
} RecipesOnlineSettings;

typedef struct {
    const char *name;
    const char *unit;
    double quantity;
    bool measured;
} RecipeIngredient;

typedef struct {
    const char *id;
    const char *title;
    const char *summary;
    unsigned int servings;
    unsigned int minutes;
    const char *tags[RECIPES_TAGS_MAX];
    size_t tag_count;
    RecipeIngredient ingredients[RECIPES_INGREDIENTS_MAX];
    size_t ingredient_count;
    const char *steps[RECIPES_STEPS_MAX];
    size_t step_count;
} Recipe;

typedef struct {
    const Recipe *entries;
    size_t count;
    /* Custom data: every text pointer is owned by this retained JSON document. */
    Recipe *owned_entries;
    struct json_object *document;
    RecipesOnlineSettings online;
    RecipesState state;
} RecipeLibrary;

typedef struct {
    RecipeLibrary *library;
    AIDPluginIO *io;
    char query[RECIPES_QUERY_MAX + 1];
    char id[RECIPES_ID_MAX + 1];
    unsigned int servings;
    bool metric;
    RecipesSource source;
    RecipesSessionResults results;
    char online_error[160];
    const char *error;
} RecipesContext;

extern const Recipe recipes_builtin[];
extern const size_t recipes_builtin_count;

bool recipes_valid_text(const char *text, size_t maximum, bool allow_empty);
bool recipes_valid_id(const char *id);
struct json_object *recipes_parse_json(const char *input, size_t length);
bool recipes_load_library(RecipeLibrary *library, const char *path);
void recipes_destroy_library(RecipeLibrary *library);
bool recipes_search(RecipesContext *context);
bool recipes_detail(RecipesContext *context);
bool recipes_append(RecipesContext *context, const char *format, ...);

void recipes_online_initialize(RecipeLibrary *library);
bool recipes_online_status(RecipesContext *context);
int recipes_online_search(RecipesContext *context);
struct json_object *recipes_http_get(RecipesContext *context, const char *host,
                                     const char *path, const char *query,
                                     const char *provider);
struct json_object *recipes_json_field(struct json_object *object, const char *name);
bool recipes_online_title(struct json_object *value, char *title, size_t capacity);
int recipes_mealdb_search(RecipesContext *context);
int recipes_wikibooks_search(RecipesContext *context);

bool recipes_state_init(RecipeLibrary *library);
void recipes_state_destroy(RecipeLibrary *library);
void recipes_cache_clear(RecipesContext *context);
void recipes_cache_store(RecipesContext *context);
bool recipes_result_add(RecipesContext *context, RecipesSource source, const char *id,
                        const char *title);
bool recipes_result_valid(const RecipesResult *result);
bool recipes_result_link(RecipesContext *context, const RecipesResult *result);
const char *recipes_source_name(RecipesSource source);
bool recipes_select(RecipesContext *context, const char *selection, RecipesResult *result);
bool recipes_bookmark_add(RecipesContext *context, const char *selection);
bool recipes_bookmark_remove(RecipesContext *context, const char *uuid);
bool recipes_bookmark_list(RecipesContext *context, unsigned int page);
bool recipes_online_detail(RecipesContext *context, const char *selection);
bool recipes_mealdb_detail(RecipesContext *context, const RecipesResult *result);
bool recipes_wikibooks_detail(RecipesContext *context, const RecipesResult *result);
bool recipes_remote_text(struct json_object *value, char *output, size_t capacity,
                         bool multiline, bool *truncated);

#endif
