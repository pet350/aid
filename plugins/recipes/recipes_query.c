/* Read-only search and rendering. No shared mutable state. */
#include "recipes.h"
#include <string.h>

static char ascii_lower(char character)
{
    if (character >= 'A' && character <= 'Z')
        return (char)(character + ('a' - 'A'));
    return character;
}

static bool contains_word(const char *text, const char *word, size_t length)
{
    for (const char *cursor = text; *cursor; ++cursor) {
        size_t matched = 0;
        while (matched < length && cursor[matched] &&
               ascii_lower(cursor[matched]) == ascii_lower(word[matched]))
            ++matched;
        if (matched == length)
            return true;
    }
    return false;
}

static bool recipe_contains(const Recipe *recipe, const char *word, size_t length)
{
    if (contains_word(recipe->id, word, length) ||
        contains_word(recipe->title, word, length) ||
        contains_word(recipe->summary, word, length))
        return true;
    for (size_t index = 0; index < recipe->tag_count; ++index)
        if (contains_word(recipe->tags[index], word, length))
            return true;
    for (size_t index = 0; index < recipe->ingredient_count; ++index)
        if (contains_word(recipe->ingredients[index].name, word, length))
            return true;
    return false;
}

static bool matches_query(const Recipe *recipe, const char *query)
{
    /* Each space-separated term must occur in at least one searchable field. */
    while (*query) {
        while (*query == ' ')
            ++query;
        if (!*query)
            break;
        const char *end = query;
        while (*end && *end != ' ')
            ++end;
        if (!recipe_contains(recipe, query, (size_t)(end - query)))
            return false;
        query = end;
    }
    return true;
}

bool recipes_search(RecipesContext *context)
{
    if (!recipes_append(context, "Local recipe library\n"))
        return false;
    size_t matched = 0;
    for (size_t index = 0; index < context->library->count; ++index) {
        const Recipe *recipe = &context->library->entries[index];
        if (!matches_query(recipe, context->query))
            continue;
        ++matched;
        if (matched > RECIPES_SEARCH_MAX)
            continue;
        if (!recipes_append(context, "- %s: %s (%u servings, about %u min)\n  %s\n",
                            recipe->id, recipe->title, recipe->servings,
                            recipe->minutes, recipe->summary))
            return false;
    }
    if (!matched)
        return recipes_append(context, "No matching local recipes. Try another ingredient or /recipes.\n");
    if (matched > RECIPES_SEARCH_MAX &&
        !recipes_append(context, "Showing %u of %zu matches; refine the search.\n",
                        RECIPES_SEARCH_MAX, matched))
        return false;
    return recipes_append(context, "Use /recipe <id> [--servings N] [--metric] for ingredients and directions.\n");
}

typedef struct {
    const char *source;
    const char *target;
    double multiplier;
} RecipeUnitConversion;

static const RecipeUnitConversion metric_conversions[] = {
    {"tsp", "mL", 4.92892159375},
    {"tbsp", "mL", 14.78676478125},
    {"cup", "mL", 236.5882365},
    {"floz", "mL", 29.5735295625},
    {"pt", "mL", 473.176473},
    {"qt", "mL", 946.352946},
    {"gal", "L", 3.785411784},
    {"oz", "g", 28.349523125},
    {"lb", "g", 453.59237}
};

static bool append_ingredient(RecipesContext *context, const RecipeIngredient *ingredient,
                              double scale)
{
    if (!ingredient->measured)
        return recipes_append(context, "- %s (as needed)\n", ingredient->name);
    double quantity = ingredient->quantity * scale;
    const char *unit = ingredient->unit;
    bool converted = false;
    if (context->metric) {
        for (size_t index = 0; index < sizeof(metric_conversions) / sizeof(metric_conversions[0]); ++index) {
            if (strcmp(unit, metric_conversions[index].source))
                continue;
            quantity *= metric_conversions[index].multiplier;
            unit = metric_conversions[index].target;
            converted = true;
            break;
        }
    }
    /* Scaling is numerical, not ingredient substitution or density estimation. */
    return recipes_append(context, "- %.*g%s%s %s\n",
                          converted ? 4 : 6, quantity,
                          *unit ? " " : "", unit, ingredient->name);
}

bool recipes_detail(RecipesContext *context)
{
    const Recipe *recipe = NULL;
    for (size_t index = 0; index < context->library->count; ++index) {
        if (!strcmp(context->id, context->library->entries[index].id)) {
            recipe = &context->library->entries[index];
            break;
        }
    }
    if (!recipe) {
        context->error = "recipe not found; use /recipes to search the local library";
        return false;
    }
    unsigned int servings = context->servings ? context->servings : recipe->servings;
    double scale = (double)servings / recipe->servings;
    if (!recipes_append(context, "%s (%s)\n%s\nServings: %u (original: %u)\n"
                        "Estimated original time: %u min\n\nIngredients:\n",
                        recipe->title, recipe->id, recipe->summary,
                        servings, recipe->servings, recipe->minutes))
        return false;
    for (size_t index = 0; index < recipe->ingredient_count; ++index)
        if (!append_ingredient(context, &recipe->ingredients[index], scale))
            return false;
    if (!recipes_append(context, "\nDirections:\n"))
        return false;
    for (size_t index = 0; index < recipe->step_count; ++index)
        if (!recipes_append(context, "%zu. %s\n", index + 1, recipe->steps[index]))
            return false;
    if (servings != recipe->servings &&
        !recipes_append(context, "\nQuantities scaled; cooking time, equipment, temperatures and seasoning may need adjustment. Directions are unchanged.\n"))
        return false;
    if (context->metric &&
        !recipes_append(context, "Metric quantities are approximate US volume/mass conversions; counts and other units are unchanged.\n"))
        return false;
    return recipes_append(context, "Source: local recipe library. Verify ingredients for allergies and dietary needs.\n");
}
