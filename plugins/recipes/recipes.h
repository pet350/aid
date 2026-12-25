/* AID optional local recipe library, native ABI 1. */
#ifndef AID_RECIPES_H
#define AID_RECIPES_H

#include "aid_plugin.h"
#include <stdbool.h>
#include <stddef.h>
#include <json-c/json.h>

#define RECIPES_VERSION "0.1.0"
#define RECIPES_FILE_MAX (256u * 1024u)
#define RECIPES_COUNT_MAX 128u
#define RECIPES_ID_MAX 48u
#define RECIPES_QUERY_MAX 160u
#define RECIPES_TAGS_MAX 8u
#define RECIPES_INGREDIENTS_MAX 24u
#define RECIPES_STEPS_MAX 12u
#define RECIPES_SERVINGS_MAX 100u
#define RECIPES_SEARCH_MAX 12u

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
} RecipeLibrary;

typedef struct {
    const RecipeLibrary *library;
    AIDPluginIO *io;
    char query[RECIPES_QUERY_MAX + 1];
    char id[RECIPES_ID_MAX + 1];
    unsigned int servings;
    bool metric;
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

#endif
