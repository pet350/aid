/* TheMealDB official V1 name search and ID lookup. */
#include "recipes.h"
#include <stdio.h>
#include <string.h>

static bool valid_meal_id(const char *id)
{
    if (!id || !*id || strlen(id) > 16 || id[0] == '0')
        return false;
    for (const char *cursor = id; *cursor; ++cursor)
        if (*cursor < '0' || *cursor > '9')
            return false;
    return true;
}

int recipes_mealdb_search(RecipesContext *context)
{
    char path[RECIPES_KEY_MAX + 64];
    snprintf(path, sizeof(path), "/api/json/v1/%s/search.php?s=",
             context->library->online.mealdb_key);
    struct json_object *document = recipes_http_get(context, "www.themealdb.com",
                                                    path, context->query, "mealdb");
    if (!document)
        return -1;

    int matches = 0;
    struct json_object *meals = NULL;
    if (!json_object_object_get_ex(document, "meals", &meals) ||
        (meals && !json_object_is_type(meals, json_type_array))) {
        snprintf(context->online_error, sizeof(context->online_error), "unexpected meal response");
        matches = -1;
        goto cleanup;
    }
    if (meals) {
        size_t total = json_object_array_length(meals);
        for (size_t index = 0; index < total && matches < (int)RECIPES_ONLINE_MAX; ++index) {
            struct json_object *meal = json_object_array_get_idx(meals, index);
            struct json_object *id_value = recipes_json_field(meal, "idMeal");
            const char *id = json_object_is_type(id_value, json_type_string) ?
                             json_object_get_string(id_value) : NULL;
            char title[161];
            if (!valid_meal_id(id) || strlen(id) != (size_t)json_object_get_string_len(id_value) ||
                !recipes_online_title(recipes_json_field(meal, "strMeal"), title, sizeof(title)))
                continue;
            if (!recipes_result_add(context, RECIPES_SOURCE_MEALDB, id, title)) {
                matches = -1;
                goto cleanup;
            }
            ++matches;
        }
        if (total && !matches) {
            snprintf(context->online_error, sizeof(context->online_error),
                     "no valid meal records in response");
            matches = -1;
        }
    }
cleanup:
    json_object_put(document);
    return matches;
}

bool recipes_mealdb_detail(RecipesContext *context, const RecipesResult *result)
{
    char path[RECIPES_KEY_MAX + 64];
    snprintf(path, sizeof(path), "/api/json/v1/%s/lookup.php?i=",
             context->library->online.mealdb_key);
    struct json_object *document = recipes_http_get(context, "www.themealdb.com",
        path, result->id, "mealdb-detail");
    if (!document) {
        context->error = context->online_error;
        return false;
    }
    bool success = false;
    struct json_object *meals = recipes_json_field(document, "meals");
    struct json_object *meal = json_object_is_type(meals, json_type_array) &&
        json_object_array_length(meals) == 1 ? json_object_array_get_idx(meals, 0) : NULL;
    struct json_object *id_value = recipes_json_field(meal, "idMeal");
    const char *id = json_object_is_type(id_value, json_type_string) ?
                     json_object_get_string(id_value) : NULL;
    char title[161], instructions[3001];
    bool truncated = false;
    if (!id || strlen(id) != (size_t)json_object_get_string_len(id_value) ||
        strcmp(id, result->id) ||
        !recipes_online_title(recipes_json_field(meal, "strMeal"), title, sizeof(title)) ||
        !recipes_remote_text(recipes_json_field(meal, "strInstructions"), instructions,
                             sizeof(instructions), true, &truncated)) {
        context->error = "TheMealDB recipe unavailable or invalid response";
        goto cleanup;
    }
    if (!recipes_append(context, "%s\nSource: TheMealDB | ", title) ||
        !recipes_result_link(context, result) ||
        !recipes_append(context, "\nServings: not reported by source; quantities unchanged.\n"
                                 "Ingredients (as provided):\n"))
        goto cleanup;
    size_t ingredient_count = 0;
    bool any_truncated = truncated;
    for (unsigned int index = 1; index <= 20; ++index) {
        char key[32], ingredient[101], measure[81];
        snprintf(key, sizeof(key), "strIngredient%u", index);
        struct json_object *value = recipes_json_field(meal, key);
        if (!recipes_remote_text(value, ingredient, sizeof(ingredient), false, &truncated))
            continue;
        any_truncated |= truncated;
        snprintf(key, sizeof(key), "strMeasure%u", index);
        if (!recipes_remote_text(recipes_json_field(meal, key), measure, sizeof(measure),
                                 false, &truncated))
            measure[0] = '\0';
        else
            any_truncated |= truncated;
        if (!recipes_append(context, "- %s%s%s\n", measure, measure[0] ? " " : "", ingredient))
            goto cleanup;
        ++ingredient_count;
    }
    if (!ingredient_count) {
        context->error = "TheMealDB recipe has no usable ingredients";
        goto cleanup;
    }
    success = recipes_append(context, "\nInstructions (source text):\n%s\n%s",
        instructions, any_truncated ? "\nSome source text was truncated; open the source for the complete recipe.\n" : "");
cleanup:
    json_object_put(document);
    return success;
}
