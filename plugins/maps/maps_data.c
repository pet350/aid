/* Convert Photon features and OpenRouteService route summaries to text. */
#include "maps.h"
#include <curl/curl.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char attribution[] =
    "Data: openrouteservice by HeiGIT (https://openrouteservice.org/), "
    "OpenStreetMap contributors (https://www.openstreetmap.org/copyright). "
    "Route results: CC BY-SA 4.0 (https://creativecommons.org/licenses/by-sa/4.0/).\n";

static struct json_object *member(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (!json_object_is_type(object, json_type_object) ||
        !json_object_object_get_ex(object, name, &value))
        return NULL;
    return value;
}

static struct json_object *array_item(struct json_object *array, size_t index)
{
    if (!json_object_is_type(array, json_type_array))
        return NULL;
    return json_object_array_get_idx(array, index);
}

static bool number(struct json_object *value, double *result)
{
    if (!json_object_is_type(value, json_type_double) &&
        !json_object_is_type(value, json_type_int))
        return false;
    *result = json_object_get_double(value);
    return isfinite(*result);
}

static bool valid_coordinates(double latitude, double longitude)
{
    return isfinite(latitude) && isfinite(longitude) &&
           latitude >= -90 && latitude <= 90 && longitude >= -180 && longitude <= 180;
}

/* Only accept two complete numeric fields as coordinates, not street names. */
static bool parse_coordinates(const char *query, MapsPlace *place)
{
    char *end = NULL;
    double latitude = strtod(query, &end);
    if (end == query)
        return false;
    while (isspace((unsigned char)*end))
        ++end;
    if (*end != ',')
        return false;
    const char *longitude_start = end + 1;
    double longitude = strtod(longitude_start, &end);
    if (end == longitude_start)
        return false;
    while (isspace((unsigned char)*end))
        ++end;
    if (*end || !valid_coordinates(latitude, longitude))
        return false;
    place->latitude = latitude;
    place->longitude = longitude;
    snprintf(place->label, sizeof(place->label), "%.6f, %.6f", latitude, longitude);
    return true;
}

static bool safe_text(struct json_object *value, char *output, size_t capacity)
{
    if (!json_object_is_type(value, json_type_string))
        return false;
    const char *text = json_object_get_string(value);
    size_t length = (size_t)json_object_get_string_len(value);
    if (!text || !length || length >= capacity || strlen(text) != length)
        return false;
    for (size_t index = 0; index < length; ++index)
        if (iscntrl((unsigned char)text[index]))
            return false;
    memcpy(output, text, length + 1);
    return true;
}

static bool read_feature(struct json_object *feature, MapsPlace *place)
{
    struct json_object *properties = member(feature, "properties");
    struct json_object *coordinates = member(member(feature, "geometry"), "coordinates");
    if (!number(array_item(coordinates, 0), &place->longitude) ||
        !number(array_item(coordinates, 1), &place->latitude) ||
        !valid_coordinates(place->latitude, place->longitude))
        return false;

    /* Photon supplies individual address fields, not a Pelias label. */
    const char *fields[] = { "name", "city", "state", "country" };
    char previous[MAPS_PLACE_MAX + 1] = "";
    place->label[0] = '\0';
    size_t length = 0;
    for (size_t index = 0; index < sizeof(fields) / sizeof(fields[0]); ++index) {
        char component[MAPS_PLACE_MAX + 1];
        if (!safe_text(member(properties, fields[index]), component, sizeof(component)) ||
            !strcasecmp(component, previous))
            continue;
        /* Do not label an unidentified feature with only state/country. */
        if (!length && index >= 2)
            return false;
        int written = snprintf(place->label + length, sizeof(place->label) - length,
                               "%s%s", length ? ", " : "", component);
        if (written < 0 || (size_t)written >= sizeof(place->label) - length)
            return false;
        length += (size_t)written;
        snprintf(previous, sizeof(previous), "%s", component);
    }
    return length > 0;
}

static bool label_matches(const char *query, const char *label)
{
    size_t length = strlen(query);
    return !strncasecmp(query, label, length) &&
           (!label[length] || label[length] == ',');
}

bool maps_resolve(MapsContext *context, const char *query, MapsPlace *place)
{
    if (parse_coordinates(query, place))
        return true;
    /* If both fields are numeric but outside valid coordinate bounds, fail
     * locally instead of sending meaningless numbers to the geocoder. */
    char *end = NULL;
    strtod(query, &end);
    if (end != query) {
        while (isspace((unsigned char)*end))
            ++end;
        if (*end == ',') {
            const char *start = end + 1;
            strtod(start, &end);
            if (end != start && !*end) {
                snprintf(context->error, sizeof(context->error), "Maps: coordinates out of range.");
                return false;
            }
        }
    }

    char path[1024];
    char *encoded = curl_easy_escape(NULL, query, 0);
    if (!encoded) {
        snprintf(context->error, sizeof(context->error), "Maps: could not encode location.");
        return false;
    }
    int written = snprintf(path, sizeof(path), "/photon/v1/api?q=%s&limit=3", encoded);
    curl_free(encoded);
    if (written < 0 || (size_t)written >= sizeof(path)) {
        snprintf(context->error, sizeof(context->error), "Maps: location too long.");
        return false;
    }

    struct json_object *document = maps_request(context, "geocoding", path, NULL);
    if (!document)
        return false;
    struct json_object *features = member(document, "features");
    size_t count = json_object_is_type(features, json_type_array) ?
                   json_object_array_length(features) : 0;
    MapsPlace candidates[3];
    size_t usable = 0;
    size_t exact_count = 0;
    size_t exact_index = 0;
    for (size_t index = 0; index < count && index < 3; ++index) {
        MapsPlace candidate;
        if (!read_feature(array_item(features, index), &candidate))
            continue;
        candidates[usable] = candidate;
        if (label_matches(query, candidate.label)) {
            ++exact_count;
            exact_index = usable;
        }
        ++usable;
    }
    bool success = false;
    if (!usable) {
        snprintf(context->error, sizeof(context->error), "Maps: no usable location found. Try city, state, country or coordinates.");
    } else if (usable == 1 || exact_count == 1) {
        *place = candidates[exact_count == 1 ? exact_index : 0];
        success = true;
    } else {
        bool formatted = maps_append(context, "Maps: ambiguous location. Specify one of these places or use coordinates:\n");
        for (size_t index = 0; index < usable && formatted; ++index)
            formatted = maps_append(context, "  %s (%.6f, %.6f)\n", candidates[index].label,
                                    candidates[index].latitude, candidates[index].longitude);
        if (formatted)
            maps_append(context, "%s", attribution);
    }
    json_object_put(document);
    return success;
}

static double distance_units(const MapsContext *context, double meters)
{
    return meters / (context->metric ? 1000.0 : 1609.344);
}

bool maps_route(MapsContext *context)
{
    char path[128];
    char body[512];
    /* json-c formats numbers in JSON locale; avoid locale-sensitive snprintf
     * for the wire representation of coordinates. */
    struct json_object *arguments = json_object_new_object();
    struct json_object *coordinates = json_object_new_array();
    if (!arguments || !coordinates) {
        json_object_put(arguments);
        json_object_put(coordinates);
        snprintf(context->error, sizeof(context->error), "Maps: out of memory.");
        return false;
    }
    json_object_object_add(arguments, "coordinates", coordinates);
    const MapsPlace *places[] = { &context->start, &context->end };
    for (size_t index = 0; index < 2; ++index) {
        struct json_object *pair = json_object_new_array();
        struct json_object *longitude = json_object_new_double(places[index]->longitude);
        struct json_object *latitude = json_object_new_double(places[index]->latitude);
        if (!pair || !longitude || !latitude) {
            json_object_put(pair);
            json_object_put(longitude);
            json_object_put(latitude);
            json_object_put(arguments);
            snprintf(context->error, sizeof(context->error), "Maps: out of memory.");
            return false;
        }
        json_object_array_add(pair, longitude);
        json_object_array_add(pair, latitude);
        json_object_array_add(coordinates, pair);
    }
    json_object_object_add(arguments, "geometry", json_object_new_boolean(false));
    json_object_object_add(arguments, "instructions", json_object_new_boolean(true));
    const char *serialized = json_object_to_json_string_ext(arguments, JSON_C_TO_STRING_PLAIN);
    int written = serialized ? snprintf(body, sizeof(body), "%s", serialized) : -1;
    json_object_put(arguments);
    if (written < 0 || (size_t)written >= sizeof(body)) {
        snprintf(context->error, sizeof(context->error), "Maps: could not format route request.");
        return false;
    }
    snprintf(path, sizeof(path), "/openrouteservice/v2/directions/%s/json", context->profile);
    struct json_object *document = maps_request(context, "routing", path, body);
    if (!document)
        return false;

    struct json_object *route = array_item(member(document, "routes"), 0);
    struct json_object *summary = member(route, "summary");
    double meters = 0, seconds = 0;
    bool valid = number(member(summary, "distance"), &meters) &&
                 number(member(summary, "duration"), &seconds) &&
                 meters >= 0 && meters <= 100000000 &&
                 seconds >= 0 && seconds <= 31536000;
    if (!valid) {
        snprintf(context->error, sizeof(context->error), "Maps: no usable route summary returned.");
        json_object_put(document);
        return false;
    }
    const char *units = context->metric ? "km" : "mi";
    unsigned long minutes = (unsigned long)ceil(seconds / 60);
    bool success = maps_append(context,
        "Route: %s to %s\nMode: %s\nDistance: %.1f %s\nEstimated travel time: %lu h %lu min (no live traffic)\n",
        context->start.label, context->end.label, context->profile,
        distance_units(context, meters), units, minutes / 60, minutes % 60);
    struct json_object *segments = member(route, "segments");
    size_t segment_count = json_object_is_type(segments, json_type_array) ?
                           json_object_array_length(segments) : 0;
    unsigned int displayed = 0;
    size_t total_steps = 0;
    for (size_t segment_index = 0; segment_index < segment_count && success; ++segment_index) {
        struct json_object *steps = member(array_item(segments, segment_index), "steps");
        size_t step_count = json_object_is_type(steps, json_type_array) ?
                            json_object_array_length(steps) : 0;
        total_steps += step_count;
        for (size_t step_index = 0; step_index < step_count && displayed < 12 && success; ++step_index) {
            struct json_object *step = array_item(steps, step_index);
            char instruction[256];
            double step_meters;
            if (!safe_text(member(step, "instruction"), instruction, sizeof(instruction)) ||
                !number(member(step, "distance"), &step_meters) ||
                step_meters < 0 || step_meters > 100000000)
                continue;
            if (!displayed)
                success = maps_append(context, "Directions (overview):\n");
            if (success)
                success = maps_append(context, "  %u. %s (%.2f %s)\n",
                                      ++displayed, instruction, distance_units(context, step_meters), units);
        }
    }
    if (success && total_steps > displayed)
        success = maps_append(context, "  %zu additional or unavailable steps omitted. Not full turn-by-turn navigation.\n",
                              total_steps - displayed);
    if (success)
        success = maps_append(context, "%s", attribution);
    json_object_put(document);
    return success;
}
