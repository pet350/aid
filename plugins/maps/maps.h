#ifndef AID_MAPS_H
#define AID_MAPS_H

#include "aid_plugin.h"
#include <stdbool.h>
#include <json-c/json_object.h>
#include <json-c/linkhash.h>

#define MAPS_VERSION "0.1.0"
#define MAPS_PLACE_MAX 200
#define MAPS_BODY_MAX (512u * 1024u)
#define MAPS_KEY_MAX 512

typedef struct {
    char api_key[MAPS_KEY_MAX + 1];
    bool debug;
#ifdef AID_MAPS_TEST
    unsigned int test_port;
#endif
} MapsSettings;

typedef struct {
    double latitude;
    double longitude;
    char label[MAPS_PLACE_MAX + 1];
} MapsPlace;

typedef struct {
    const MapsSettings *settings;
    AIDPluginIO *io;
    char origin[MAPS_PLACE_MAX + 1];
    char destination[MAPS_PLACE_MAX + 1];
    char profile[24];
    bool metric;
    MapsPlace start;
    MapsPlace end;
    char error[256];
} MapsContext;

bool maps_append(MapsContext *context, const char *format, ...);
struct json_object *maps_parse_json(const char *input, size_t length);
struct json_object *maps_request(MapsContext *context, const char *stage,
                                 const char *path, const char *body);
bool maps_resolve(MapsContext *context, const char *query, MapsPlace *place);
bool maps_route(MapsContext *context);

#endif
