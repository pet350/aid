/* Untrusted search results are treated as plain data, not instructions.
 * Retain UTF-8 at character boundaries; remove terminal and bidi controls. */
#include "web.h"
#include <stdio.h>
#include <string.h>

size_t web_decode_utf8(const unsigned char *source, size_t remaining, uint32_t *codepoint)
{
    unsigned char first = source[0];
    if (first < 0x80) { *codepoint = first; return 1; }
    size_t width = first >= 0xc2 && first <= 0xdf ? 2 :
                   first >= 0xe0 && first <= 0xef ? 3 :
                   first >= 0xf0 && first <= 0xf4 ? 4 : 0;
    if (!width || width > remaining) return 0;
    uint32_t value = first & (0x7fu >> width);
    for (size_t index = 1; index < width; ++index) {
        if ((source[index] & 0xc0) != 0x80) return 0;
        value = (value << 6) | (source[index] & 0x3f);
    }
    if ((width == 2 && value < 0x80) || (width == 3 && value < 0x800) ||
        (width == 4 && value < 0x10000) || value > 0x10ffff ||
        (value >= 0xd800 && value <= 0xdfff)) return 0;
    *codepoint = value;
    return width;
}

bool web_unsafe_character(uint32_t codepoint)
{
    return codepoint <= 0x20 || (codepoint >= 0x7f && codepoint <= 0x9f) ||
        codepoint == 0xad || codepoint == 0x061c ||
        (codepoint >= 0x2000 && codepoint <= 0x200f) ||
        (codepoint >= 0x2028 && codepoint <= 0x202f) ||
        (codepoint >= 0x2060 && codepoint <= 0x206f) || codepoint == 0xfeff;
}

bool web_clean_text(const char *source, size_t length, char *output, size_t capacity)
{
    if (!capacity) return false;
    size_t used = 0;
    bool pending_space = false;
    for (size_t index = 0; index < length;) {
        uint32_t codepoint = 0;
        size_t width = web_decode_utf8((const unsigned char *)source + index, length - index, &codepoint);
        if (!width || web_unsafe_character(codepoint)) {
            pending_space = used != 0;
            index += width ? width : 1;
            continue;
        }
        size_t required = width + (pending_space ? 1u : 0u);
        if (required >= capacity - used) break;
        if (pending_space) output[used++] = ' ';
        memcpy(output + used, source + index, width);
        used += width;
        index += width;
        pending_space = false;
    }
    output[used] = 0;
    return used != 0;
}

bool web_safe_url(const char *url, size_t length)
{
    if (!url || length == 0 || strlen(url) != length) return false;
    size_t prefix = !strncmp(url, "https://", 8) ? 8u :
                    !strncmp(url, "http://", 7) ? 7u : 0u;
    if (!prefix || length <= prefix) return false;
    for (size_t index = 0; index < length; ++index) {
        unsigned char character = (unsigned char)url[index];
        if (character <= 32 || character >= 127 || strchr("<>\"'\\`", character))
            return false;
    }
    const char *authority = url + prefix;
    size_t authority_length = strcspn(authority, "/?#");
    return authority_length && !memchr(authority, '@', authority_length) &&
           !memchr(authority, '%', authority_length);
}

static bool string_field(struct json_object *object, const char *key, const char **value, size_t *length)
{
    struct json_object *field = NULL;
    if (!json_object_object_get_ex(object, key, &field) ||
        !json_object_is_type(field, json_type_string)) return false;
    *value = json_object_get_string(field);
    *length = (size_t)json_object_get_string_len(field);
    return *value && strlen(*value) == *length;
}

bool web_collect(WebRequestContext *request, struct json_object *response)
{
    struct json_object *results = NULL;
    if (!json_object_object_get_ex(response, "results", &results) ||
        !json_object_is_type(results, json_type_array)) {
        snprintf(request->error, sizeof(request->error), "Web: invalid search results.");
        return false;
    }
    size_t count = json_object_array_length(results);
    for (size_t index = 0; index < count && index < 128 &&
         request->results.count < request->plugin->config.max_results; ++index) {
        struct json_object *entry = json_object_array_get_idx(results, index);
        if (!json_object_is_type(entry, json_type_object)) continue;
        const char *url = NULL, *title = NULL, *snippet = NULL;
        size_t url_length = 0, title_length = 0, snippet_length = 0;
        if (!string_field(entry, "url", &url, &url_length) || url_length > WEB_URL_MAX ||
            !web_safe_url(url, url_length) ||
            !string_field(entry, "title", &title, &title_length)) continue;
        bool duplicate = false;
        for (size_t prior = 0; prior < request->results.count; ++prior)
            if (!strcmp(request->results.entries[prior].url, url)) duplicate = true;
        if (duplicate) continue;
        WebResult result = {0};
        if (!web_clean_text(title, title_length, result.title, sizeof(result.title))) continue;
        memcpy(result.url, url, url_length + 1);
        if (string_field(entry, "content", &snippet, &snippet_length))
            web_clean_text(snippet, snippet_length, result.snippet, sizeof(result.snippet));
        request->results.entries[request->results.count++] = result;
    }
    struct json_object *unresponsive = NULL;
    if (!request->results.count && json_object_object_get_ex(response, "unresponsive_engines", &unresponsive) &&
        json_object_is_type(unresponsive, json_type_array) && json_object_array_length(unresponsive)) {
        snprintf(request->error, sizeof(request->error), "Web: no usable results; one or more search engines did not respond.");
        return false;
    }
    return true;
}
