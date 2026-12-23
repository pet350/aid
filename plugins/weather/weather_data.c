/* Geocoding, forecast parsing, and bounded text rendering. */
#include "weather.h"
#include <curl/curl.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static struct json_object *field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

static struct json_object *array_item(struct json_object *array, size_t index)
{
    if (!json_object_is_type(array, json_type_array) ||
        index >= json_object_array_length(array))
        return NULL;
    return json_object_array_get_idx(array, index);
}

static bool number_value(struct json_object *value, double *number)
{
    if (!json_object_is_type(value, json_type_double) &&
        !json_object_is_type(value, json_type_int))
        return false;
    *number = json_object_get_double(value);
    return isfinite(*number);
}

/* All provider-supplied text is display data, not executable terminal escapes. */
static const char *safe_string(struct json_object *value)
{
    if (!json_object_is_type(value, json_type_string))
        return "";
    const char *string = json_object_get_string(value);
    if (!string || strlen(string) != (size_t)json_object_get_string_len(value))
        return "";
    for (const unsigned char *character = (const unsigned char *)string;
         *character; ++character) {
        if (iscntrl(*character))
            return "";
    }
    return string;
}

static void strip_spaces(char *text)
{
    size_t leading = 0;
    while (isspace((unsigned char)text[leading]))
        ++leading;
    if (leading)
        memmove(text, text + leading, strlen(text + leading) + 1);
    size_t length = strlen(text);
    while (length && isspace((unsigned char)text[length - 1]))
        text[--length] = '\0';
}

static void endpoint(const WeatherContext *context, bool geocoding,
                     char *buffer, size_t capacity)
{
#ifdef AID_WEATHER_TEST
    if (context->settings->test_port) {
        snprintf(buffer, capacity, "http://127.0.0.1:%u/v1/%s",
                 context->settings->test_port, geocoding ? "search" : "forecast");
        return;
    }
#else
    (void)context;
#endif
    snprintf(buffer, capacity, "%s", geocoding ?
             "https://geocoding-api.open-meteo.com/v1/search" :
             "https://api.open-meteo.com/v1/forecast");
}

/* Return 1 for coordinates, 0 for a place name, -1 for an invalid pair. */
static int parse_coordinates(WeatherContext *context)
{
    char *latitude_end = NULL;
    char *longitude_end = NULL;
    double latitude = strtod(context->location, &latitude_end);
    if (latitude_end == context->location)
        return 0;
    while (isspace((unsigned char)*latitude_end))
        ++latitude_end;
    if (*latitude_end != ',')
        return 0;
    const char *longitude_start = latitude_end + 1;
    double longitude = strtod(longitude_start, &longitude_end);
    if (longitude_end == longitude_start)
        return -1;
    while (isspace((unsigned char)*longitude_end))
        ++longitude_end;
    if (*longitude_end || !isfinite(latitude) || !isfinite(longitude) ||
        latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180)
        return -1;
    context->place.latitude = latitude;
    context->place.longitude = longitude;
    snprintf(context->place.label, sizeof(context->place.label),
             "%.4f, %.4f", latitude, longitude);
    return 1;
}

static const char *us_state_name(const char *region)
{
    static const struct { const char *code; const char *name; } states[] = {
        {"AL","Alabama"}, {"AK","Alaska"}, {"AZ","Arizona"}, {"AR","Arkansas"},
        {"CA","California"}, {"CO","Colorado"}, {"CT","Connecticut"},
        {"DE","Delaware"}, {"DC","District of Columbia"}, {"FL","Florida"},
        {"GA","Georgia"}, {"HI","Hawaii"}, {"ID","Idaho"}, {"IL","Illinois"},
        {"IN","Indiana"}, {"IA","Iowa"}, {"KS","Kansas"}, {"KY","Kentucky"},
        {"LA","Louisiana"}, {"ME","Maine"}, {"MD","Maryland"},
        {"MA","Massachusetts"}, {"MI","Michigan"}, {"MN","Minnesota"},
        {"MS","Mississippi"}, {"MO","Missouri"}, {"MT","Montana"},
        {"NE","Nebraska"}, {"NV","Nevada"}, {"NH","New Hampshire"},
        {"NJ","New Jersey"}, {"NM","New Mexico"}, {"NY","New York"},
        {"NC","North Carolina"}, {"ND","North Dakota"}, {"OH","Ohio"},
        {"OK","Oklahoma"}, {"OR","Oregon"}, {"PA","Pennsylvania"},
        {"RI","Rhode Island"}, {"SC","South Carolina"}, {"SD","South Dakota"},
        {"TN","Tennessee"}, {"TX","Texas"}, {"UT","Utah"}, {"VT","Vermont"},
        {"VA","Virginia"}, {"WA","Washington"}, {"WV","West Virginia"},
        {"WI","Wisconsin"}, {"WY","Wyoming"}
    };
    for (size_t index = 0; index < sizeof(states) / sizeof(states[0]); ++index)
        if (strcasecmp(region, states[index].code) == 0)
            return states[index].name;
    return NULL;
}

static bool postal_code(const char *location)
{
    if (strlen(location) != 5)
        return false;
    for (size_t index = 0; index < 5; ++index)
        if (location[index] < '0' || location[index] > '9')
            return false;
    return true;
}

static bool geocoded_place(struct json_object *candidate, WeatherPlace *place)
{
    const char *name = safe_string(field(candidate, "name"));
    const char *region = safe_string(field(candidate, "admin1"));
    const char *country = safe_string(field(candidate, "country"));
    if (!*name || !number_value(field(candidate, "latitude"), &place->latitude) ||
        !number_value(field(candidate, "longitude"), &place->longitude) ||
        place->latitude < -90 || place->latitude > 90 ||
        place->longitude < -180 || place->longitude > 180)
        return false;

    int written = snprintf(place->label, sizeof(place->label), "%s%s%s%s%s",
                           name, *region ? ", " : "", region,
                           *country ? ", " : "", country);
    return written >= 0 && (size_t)written < sizeof(place->label);
}

bool weather_resolve(WeatherContext *context)
{
    int coordinates = parse_coordinates(context);
    if (coordinates > 0)
        return true;
    if (coordinates < 0) {
        snprintf(context->error, sizeof(context->error),
                 "Weather: invalid coordinates. Use latitude (-90 to 90),longitude (-180 to 180).");
        return false;
    }

    /* Search the city separately: the geocoder expects a name or postal code,
     * not a combined city/state string. Filter its candidates locally. */
    char location[sizeof(context->location)];
    memcpy(location, context->location, sizeof(location));
    char *region = strchr(location, ',');
    if (region) {
        *region++ = '\0';
        strip_spaces(region);
        if (!*region || strchr(region, ',')) {
            snprintf(context->error, sizeof(context->error),
                     "Weather: use city, region (or --country XX city, region).");
            return false;
        }
    }
    strip_spaces(location);
    if (strlen(location) < 2) {
        snprintf(context->error, sizeof(context->error), "Weather: enter a place of at least two characters.");
        return false;
    }
    bool is_postal = postal_code(location);
    if (is_postal && !context->country[0])
        memcpy(context->country, "US", 3);

    const char *state_name = NULL;
    if (region && (!context->country[0] || strcmp(context->country, "US") == 0)) {
        state_name = us_state_name(region);
        if (state_name && !context->country[0])
            memcpy(context->country, "US", 3);
    }

    CURL *request = curl_easy_init();
    if (!request) {
        snprintf(context->error, sizeof(context->error), "Weather: out of memory.");
        return false;
    }
    char *escaped = curl_easy_escape(request, location, 0);
    if (!escaped) {
        curl_easy_cleanup(request);
        snprintf(context->error, sizeof(context->error), "Weather: out of memory.");
        return false;
    }
    char base[128], url[1024];
    endpoint(context, true, base, sizeof(base));
    int written = snprintf(url, sizeof(url), "%s?name=%s&count=%u&language=en&format=json%s%s",
                           base, escaped, region ? 100u : 20u,
                           context->country[0] ? "&countryCode=" : "", context->country);
    curl_free(escaped);
    curl_easy_cleanup(request);
    if (written < 0 || (size_t)written >= sizeof(url)) {
        snprintf(context->error, sizeof(context->error), "Weather: location is too long.");
        return false;
    }

    struct json_object *document = weather_get_json(context, "geocoding", url);
    if (!document)
        return false;
    struct json_object *results = field(document, "results");
    WeatherPlace choices[5];
    size_t choice_count = 0;
    bool exact_found = false;
    size_t count = json_object_is_type(results, json_type_array) ?
                   json_object_array_length(results) : 0;
    for (size_t index = 0; index < count; ++index) {
        struct json_object *candidate = array_item(results, index);
        const char *candidate_name = safe_string(field(candidate, "name"));
        const char *candidate_region = safe_string(field(candidate, "admin1"));
        const char *candidate_country = safe_string(field(candidate, "country"));
        const char *candidate_code = safe_string(field(candidate, "country_code"));
        if (context->country[0] && strcasecmp(context->country, candidate_code) != 0)
            continue;
        if (region && strcasecmp(region, candidate_region) != 0 &&
            strcasecmp(region, candidate_country) != 0 &&
            (!state_name || strcasecmp(state_name, candidate_region) != 0))
            continue;

        WeatherPlace place;
        if (!geocoded_place(candidate, &place))
            continue;
        bool exact = strcasecmp(location, candidate_name) == 0;
        if (exact_found && !exact)
            continue;
        if (exact && !exact_found) {
            choice_count = 0;
            exact_found = true;
        }
        bool duplicate = false;
        for (size_t choice = 0; choice < choice_count; ++choice) {
            if (strcmp(choices[choice].label, place.label) == 0 &&
                fabs(choices[choice].latitude - place.latitude) < 0.01 &&
                fabs(choices[choice].longitude - place.longitude) < 0.01)
                duplicate = true;
        }
        if (!duplicate && choice_count < sizeof(choices) / sizeof(choices[0]))
            choices[choice_count++] = place;
    }
    json_object_put(document);
    if (!choice_count) {
        snprintf(context->error, sizeof(context->error),
                 "Weather: no matching place. Try a city, full region, --country XX, or coordinates.");
        return false;
    }
    if (choice_count > 1 && !is_postal) {
        if (!weather_append(context, "Weather: multiple matching locations. Specify coordinates or a region:\n"))
            return false;
        for (size_t index = 0; index < choice_count; ++index)
            if (!weather_append(context, "  %s (%.4f, %.4f)\n",
                                choices[index].label, choices[index].latitude,
                                choices[index].longitude))
                return false;
        weather_append(context, "Location data: GeoNames (https://www.geonames.org/), CC BY 4.0.\n");
        return false;
    }
    context->place = choices[0];
    return true;
}

static const char *condition(struct json_object *value)
{
    double code;
    if (!number_value(value, &code) || code < 0 || code > 99 || code != (int)code)
        return "Unknown";
    switch ((int)code) {
    case 0: return "Clear";
    case 1: return "Mainly clear";
    case 2: return "Partly cloudy";
    case 3: return "Overcast";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: return "Drizzle";
    case 56: case 57: return "Freezing drizzle";
    case 61: case 63: case 65: return "Rain";
    case 66: case 67: return "Freezing rain";
    case 71: case 73: case 75: return "Snow";
    case 77: return "Snow grains";
    case 80: case 81: case 82: return "Rain showers";
    case 85: case 86: return "Snow showers";
    case 95: case 96: case 99: return "Thunderstorm";
    default: return "Unknown";
    }
}

static void format_number(struct json_object *value, const char *unit,
                          char *buffer, size_t capacity)
{
    double number;
    if (!number_value(value, &number) || fabs(number) > 100000.0) {
        snprintf(buffer, capacity, "N/A");
        return;
    }
    snprintf(buffer, capacity, "%.0f%s", number, unit);
}

static bool render_forecast(WeatherContext *context, struct json_object *document)
{
    struct json_object *current = field(document, "current");
    struct json_object *daily = field(document, "daily");
    struct json_object *dates = field(daily, "time");
    if (!json_object_is_type(current, json_type_object) ||
        !json_object_is_type(dates, json_type_array) ||
        json_object_array_length(dates) == 0) {
        snprintf(context->error, sizeof(context->error), "Weather: provider returned no current conditions or forecast.");
        return false;
    }
    const char *temperature_unit = context->metric ? " C" : " F";
    const char *speed_unit = context->metric ? " km/h" : " mph";
    char temperature[24], apparent[24], humidity[24], wind[24], direction[24], gusts[24];
    format_number(field(current, "temperature_2m"), temperature_unit, temperature, sizeof(temperature));
    format_number(field(current, "apparent_temperature"), temperature_unit, apparent, sizeof(apparent));
    format_number(field(current, "relative_humidity_2m"), "%", humidity, sizeof(humidity));
    format_number(field(current, "wind_speed_10m"), speed_unit, wind, sizeof(wind));
    format_number(field(current, "wind_direction_10m"), " deg", direction, sizeof(direction));
    format_number(field(current, "wind_gusts_10m"), speed_unit, gusts, sizeof(gusts));
    const char *time = safe_string(field(current, "time"));
    const char *timezone = safe_string(field(document, "timezone"));
    if (!weather_append(context, "Weather for %s\n"
                        "Current conditions (model estimate): %s %s\n"
                        "  %s | Temperature: %s | Feels like: %s\n"
                        "  Humidity: %s | Wind: %s from %s | Gusts: %s\n\n"
                        "Forecast (local dates):\n",
                        context->place.label, *time ? time : "time unavailable", timezone,
                        condition(field(current, "weather_code")), temperature, apparent,
                        humidity, wind, direction, gusts))
        return false;

    size_t count = json_object_array_length(dates);
    if (count > context->days)
        count = context->days;
    for (size_t index = 0; index < count; ++index) {
        char high[24], low[24], precipitation[24];
        format_number(array_item(field(daily, "temperature_2m_max"), index),
                      temperature_unit, high, sizeof(high));
        format_number(array_item(field(daily, "temperature_2m_min"), index),
                      temperature_unit, low, sizeof(low));
        format_number(array_item(field(daily, "precipitation_probability_max"), index),
                      "%", precipitation, sizeof(precipitation));
        const char *date = safe_string(array_item(dates, index));
        if (!weather_append(context, "  %s: %s | High %s | Low %s | Precipitation %s\n",
                            *date ? date : "Date unavailable",
                            condition(array_item(field(daily, "weather_code"), index)),
                            high, low, precipitation))
            return false;
    }

    return weather_append(context,
        "\nData: Open-Meteo (https://open-meteo.com/), formatted.\n"
        "Location data: GeoNames (https://www.geonames.org/).\n"
        "CC BY 4.0: https://creativecommons.org/licenses/by/4.0/\n");
}

bool weather_forecast(WeatherContext *context)
{
    char base[128], url[1024];
    endpoint(context, false, base, sizeof(base));
    int written = snprintf(url, sizeof(url),
        "%s?latitude=%.6f&longitude=%.6f"
        "&current=temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,"
        "wind_speed_10m,wind_direction_10m,wind_gusts_10m"
        "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
        "&forecast_days=%u&timezone=auto&temperature_unit=%s&wind_speed_unit=%s",
        base, context->place.latitude, context->place.longitude, context->days,
        context->metric ? "celsius" : "fahrenheit", context->metric ? "kmh" : "mph");
    if (written < 0 || (size_t)written >= sizeof(url)) {
        snprintf(context->error, sizeof(context->error), "Weather: request is too long.");
        return false;
    }
    struct json_object *document = weather_get_json(context, "forecast", url);
    if (!document)
        return false;
    bool success = render_forecast(context, document);
    json_object_put(document);
    return success;
}
