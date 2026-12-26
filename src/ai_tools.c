// Part of AID. Bounded model-controlled plugin dispatch.
#include "ai_tools.h"
#include "plugin_manager.h"
#include "logging.h"
#include <json-c/json_c_version.h>
#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

struct json_object *aid_tools_parse_json(const char *text, size_t limit)
{
    if (!text)
        return NULL;
    size_t length = strnlen(text, limit + 1);
    if (!length || length > limit || length > INT_MAX)
        return NULL;
    struct json_tokener *parser = json_tokener_new_ex(24);
    if (!parser)
        return NULL;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *document = json_tokener_parse_ex(parser, text, (int)length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    while (consumed < length && isspace((unsigned char)text[consumed]))
        ++consumed;
    if (json_tokener_get_error(parser) != json_tokener_success ||
        consumed != length || !json_object_is_type(document, json_type_object)) {
        if (document)
            json_object_put(document);
        document = NULL;
    }
    json_tokener_free(parser);
    return document;
}

static struct json_object *field(struct json_object *object, const char *name)
{
    struct json_object *value = NULL;
    if (json_object_is_type(object, json_type_object))
        json_object_object_get_ex(object, name, &value);
    return value;
}

static const char *string_field(struct json_object *object, const char *name)
{
    struct json_object *value = field(object, name);
    if (!json_object_is_type(value, json_type_string))
        return NULL;
    const char *text = json_object_get_string(value);
    return text && strlen(text) == (size_t)json_object_get_string_len(value) ? text : NULL;
}

static gboolean number(struct json_object *object, double *value)
{
    if (!json_object_is_type(object, json_type_int) &&
        !json_object_is_type(object, json_type_double))
        return FALSE;
    *value = json_object_get_double(object);
    return isfinite(*value);
}

static gboolean integer(struct json_object *object, double *value)
{
    return number(object, value) && *value >= INT_MIN && *value <= INT_MAX &&
           (double)(int)*value == *value;
}

/* A deliberately small JSON Schema subset. Unknown schema keywords are rejected,
 * not silently ignored. Parameters must be flat, bounded primitive values.
 * The provider gets the same schema that the host validates. */
static gboolean valid_property(struct json_object *property)
{
    const char *type = string_field(property, "type");
    if (!type)
        return FALSE;
    gboolean is_string = !strcmp(type, "string");
    gboolean is_integer = !strcmp(type, "integer");
    gboolean is_boolean = !strcmp(type, "boolean");
    gboolean is_number = !strcmp(type, "number");
    if (!is_string && !is_integer && !is_boolean && !is_number)
        return FALSE;
    json_object_object_foreach(property, keyword, constraint) {
        if (!strcmp(keyword, "type") || !strcmp(keyword, "description")) {
            if (!json_object_is_type(constraint, json_type_string))
                return FALSE;
        } else if (!strcmp(keyword, "minLength") || !strcmp(keyword, "maxLength")) {
            double length;
            if (!is_string || !integer(constraint, &length) || length < 0 ||
                length > AID_PLUGIN_MAX_INPUT)
                return FALSE;
        } else if (!strcmp(keyword, "minimum") || !strcmp(keyword, "maximum")) {
            double bound;
            if ((!is_integer && !is_number) || !number(constraint, &bound))
                return FALSE;
        } else {
            return FALSE;
        }
    }
    double minimum, maximum;
    if (number(field(property, "minimum"), &minimum) &&
        number(field(property, "maximum"), &maximum) && minimum > maximum)
        return FALSE;
    if (number(field(property, "minLength"), &minimum) &&
        number(field(property, "maxLength"), &maximum) && minimum > maximum)
        return FALSE;
    return TRUE;
}

static gboolean valid_schema(struct json_object *schema)
{
    const char *type = string_field(schema, "type");
    struct json_object *properties = field(schema, "properties");
    if (!type || strcmp(type, "object") ||
        !json_object_is_type(properties, json_type_object) ||
        json_object_object_length(properties) > 16)
        return FALSE;
    json_object_object_foreach(schema, keyword, value) {
        if (!strcmp(keyword, "type") || !strcmp(keyword, "properties"))
            continue;
        if (!strcmp(keyword, "description") && json_object_is_type(value, json_type_string))
            continue;
        if (!strcmp(keyword, "additionalProperties") &&
            json_object_is_type(value, json_type_boolean) && !json_object_get_boolean(value))
            continue;
        if (!strcmp(keyword, "required") && json_object_is_type(value, json_type_array))
            continue;
        return FALSE;
    }
    struct json_object *additional = field(schema, "additionalProperties");
    if (!json_object_is_type(additional, json_type_boolean) || json_object_get_boolean(additional))
        return FALSE;
    json_object_object_foreach(properties, property_name, property) {
        if (!*property_name || strlen(property_name) > 64 || !valid_property(property))
            return FALSE;
    }
    struct json_object *required = field(schema, "required");
    if (required) {
        if (!json_object_is_type(required, json_type_array) ||
            json_object_array_length(required) > 16)
            return FALSE;
        for (size_t index = 0; index < json_object_array_length(required); ++index) {
            struct json_object *item = json_object_array_get_idx(required, index);
            if (!json_object_is_type(item, json_type_string))
                return FALSE;
            const char *name = json_object_get_string(item);
            if (!name || strlen(name) != (size_t)json_object_get_string_len(item) ||
                !field(properties, name))
                return FALSE;
        }
    }
    return TRUE;
}

static gboolean valid_arguments(const AidToolEntry *entry, struct json_object *arguments)
{
    if (!json_object_is_type(arguments, json_type_object))
        return FALSE;
    struct json_object *properties = field(entry->schema, "properties");
    struct json_object *required = field(entry->schema, "required");
    if (required) {
        for (size_t index = 0; index < json_object_array_length(required); ++index) {
            const char *name = json_object_get_string(json_object_array_get_idx(required, index));
            if (!field(arguments, name))
                return FALSE;
        }
    }
    json_object_object_foreach(arguments, name, value) {
        struct json_object *property = field(properties, name);
        const char *type = string_field(property, "type");
        if (!type)
            return FALSE;
        double measured = 0, bound;
        if (!strcmp(type, "string")) {
            if (!json_object_is_type(value, json_type_string))
                return FALSE;
            const char *text = json_object_get_string(value);
            size_t length = (size_t)json_object_get_string_len(value);
            if (!text || strlen(text) != length || length > AID_PLUGIN_MAX_INPUT)
                return FALSE;
            for (size_t index = 0; index < length; ++index) {
                if (iscntrl((unsigned char)text[index]))
                    return FALSE;
            }
            measured = (double)length;
            if ((number(field(property, "minLength"), &bound) && measured < bound) ||
                (number(field(property, "maxLength"), &bound) && measured > bound))
                return FALSE;
        } else if (!strcmp(type, "boolean")) {
            if (!json_object_is_type(value, json_type_boolean))
                return FALSE;
        } else {
            if ((!strcmp(type, "integer") ? !integer(value, &measured) : !number(value, &measured)) ||
                (number(field(property, "minimum"), &bound) && measured < bound) ||
                (number(field(property, "maximum"), &bound) && measured > bound))
                return FALSE;
        }
    }
    return TRUE;
}

void aid_tools_init(AidToolContext *tools, AidSession *session,
                    gboolean privileged_at_enqueue, guint64 auth_generation)
{
    memset(tools, 0, sizeof(*tools));
    tools->session = session;
    tools->privileged_at_enqueue = privileged_at_enqueue;
    tools->auth_generation = auth_generation;
    if (!session || !session->owner_context)
        return;
    DaemonContext *dc = session->owner_context;
    const uint32_t required_flags = AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT;
    pthread_mutex_lock(&dc->plugins.mutex);
    if (dc->plugins.enabled && dc->plugins.ai_tools_enabled) {
        for (size_t index = 0; index < dc->plugins.count && tools->count < AID_MAX_AI_TOOLS; ++index) {
            AidPlugin *plugin = &dc->plugins.entries[index];
            if (!plugin->enabled)
                continue;
            for (size_t operation_index = 0; operation_index < plugin->descriptor->operation_count &&
                 tools->count < AID_MAX_AI_TOOLS; ++operation_index) {
                const AIDPluginOperation *operation = &plugin->descriptor->operations[operation_index];
                const char *name = operation->command + 1;
                if ((operation->flags & required_flags) != required_flags ||
                    ((operation->flags & AID_PLUGIN_PRIVILEGED) &&
                     !(operation->flags & AID_PLUGIN_AI_RESTRICTED_READ)) ||
                    !((*name >= 'a' && *name <= 'z') || *name == '_'))
                    continue;
                tools->entries[tools->count++].operation = operation;
            }
        }
    }
    pthread_mutex_unlock(&dc->plugins.mutex);

    /* Parse trusted plugin schemas outside the registry lock. Invalid definitions
     * do not affect manual dispatch and are not advertised to the model. */
    size_t accepted = 0;
    for (size_t index = 0; index < tools->count; ++index) {
        const AIDPluginOperation *operation = tools->entries[index].operation;
        gboolean restricted = (operation->flags & AID_PLUGIN_AI_RESTRICTED_READ) != 0;
        if (restricted && !aid_plugins_ai_read_allowed(dc, session, operation,
                                                       privileged_at_enqueue, auth_generation))
            continue;
        struct json_object *schema = aid_tools_parse_json(operation->parameters_json, 4096);
        if (!schema || !valid_schema(schema)) {
            if (schema)
                json_object_put(schema);
            AID_WARN(dc, "TOOL", "not advertising unsupported schema for %s", operation->command);
            continue;
        }
        tools->entries[accepted++] = (AidToolEntry){ operation, schema };
        if (restricted) tools->restricted_turn = TRUE;
    }
    tools->count = accepted;
}

void aid_tools_free(AidToolContext *tools)
{
    for (size_t index = 0; index < tools->count; ++index)
        json_object_put(tools->entries[index].schema);
    tools->count = 0;
}

char *aid_tools_call(AidToolContext *tools, const char *name,
                    struct json_object *arguments, gboolean *success)
{
    *success = FALSE;
    if (tools->calls >= AID_MAX_TOOL_CALLS)
        return strdup("% AI tool call limit reached.");
    ++tools->calls;  /* Invalid calls also consume budget. */
    if (!name || strlen(name) > 48)
        return strdup("% Invalid AI tool name.");
    for (size_t index = 0; index < tools->count; ++index) {
        const AidToolEntry *entry = &tools->entries[index];
        if (strcmp(name, entry->operation->command + 1))
            continue;
        if (!valid_arguments(entry, arguments))
            return strdup("% Invalid AI tool arguments.");
        const char *json_input = json_object_to_json_string_ext(arguments, JSON_C_TO_STRING_PLAIN);
        if (!json_input || strlen(json_input) > AID_PLUGIN_MAX_INPUT)
            return strdup("% AI tool input exceeds maximum size.");
        return aid_plugins_execute_ai(tools->session->owner_context, tools->session,
                                      entry->operation, json_input, tools->privileged_at_enqueue,
                                      tools->auth_generation, success);
    }
    return strdup("% AI tool is unavailable or unauthorized.");
}
