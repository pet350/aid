/* AID weather plugin private context. By Peter Talbott, assisted by OpenAI. */
#ifndef AID_WEATHER_H
#define AID_WEATHER_H

#include "aid_plugin.h"
#include <stdbool.h>
#include <json-c/json.h>

#define WEATHER_VERSION "0.2.0"
#define WEATHER_LOCATION_MAX 160
#define WEATHER_BODY_MAX (128u * 1024u)

typedef struct {
    bool debug;
#ifdef AID_WEATHER_TEST
    unsigned int test_port;
#endif
} WeatherSettings;

typedef struct {
    double latitude;
    double longitude;
    char label[256];
} WeatherPlace;

typedef struct {
    const WeatherSettings *settings;
    AIDPluginIO *io;
    char location[WEATHER_LOCATION_MAX + 1];
    char country[3];
    unsigned int days;
    bool metric;
    WeatherPlace place;
    char error[256];
} WeatherContext;

bool weather_append(WeatherContext *context, const char *format, ...);
struct json_object *weather_get_json(WeatherContext *context,
                                     const char *stage, const char *url);
bool weather_resolve(WeatherContext *context);
bool weather_forecast(WeatherContext *context);

#endif
