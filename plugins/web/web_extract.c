/* Bounded, best-effort UTF-8 text extraction. Not a browser/DOM: it never
 * executes scripts, evaluates CSS, resolves entities externally, or loads
 * any secondary resource. Deliberately accepts only basic text and HTML. */
#include "web.h"
#include <ctype.h>
#include <string.h>
#include <strings.h>

typedef struct {
    char *text;
    size_t capacity;
    size_t used;
    unsigned boundary;
    bool truncated;
} WebText;

static void boundary(WebText *text, unsigned kind)
{
    if (text->used && text->boundary < kind) text->boundary = kind;
}

static void emit(WebText *text, uint32_t codepoint)
{
    if (web_unsafe_character(codepoint) || codepoint == 0xa0) {
        boundary(text, codepoint == '\n' || codepoint == '\r' || codepoint == 0x2028 ||
                 codepoint == 0x2029 ? 2 : 1);
        return;
    }
    if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
        return;
    unsigned char encoded[4];
    size_t width;
    if (codepoint <= 0x7f) { encoded[0] = (unsigned char)codepoint; width = 1; }
    else if (codepoint <= 0x7ff) {
        encoded[0] = (unsigned char)(0xc0 | (codepoint >> 6));
        encoded[1] = (unsigned char)(0x80 | (codepoint & 0x3f)); width = 2;
    } else if (codepoint <= 0xffff) {
        encoded[0] = (unsigned char)(0xe0 | (codepoint >> 12));
        encoded[1] = (unsigned char)(0x80 | ((codepoint >> 6) & 0x3f));
        encoded[2] = (unsigned char)(0x80 | (codepoint & 0x3f)); width = 3;
    } else {
        encoded[0] = (unsigned char)(0xf0 | (codepoint >> 18));
        encoded[1] = (unsigned char)(0x80 | ((codepoint >> 12) & 0x3f));
        encoded[2] = (unsigned char)(0x80 | ((codepoint >> 6) & 0x3f));
        encoded[3] = (unsigned char)(0x80 | (codepoint & 0x3f)); width = 4;
    }
    if (width + !!text->boundary >= text->capacity - text->used) {
        text->truncated = true;
        return;
    }
    if (text->boundary) text->text[text->used++] = text->boundary == 2 ? '\n' : ' ';
    text->boundary = 0;
    memcpy(text->text + text->used, encoded, width);
    text->used += width;
}

static bool equals(const char *source, size_t length, const char *name)
{
    return strlen(name) == length && !strncasecmp(source, name, length);
}

static bool one_of(const char *name, size_t length, const char *const *names, size_t count)
{
    for (size_t index = 0; index < count; ++index)
        if (equals(name, length, names[index])) return true;
    return false;
}

static size_t entity(const char *source, size_t length, uint32_t *codepoint)
{
    if (length < 3 || source[0] != '&') return 0;
    size_t end = 1;
    while (end < length && end <= 16 && source[end] != ';' &&
           (isalnum((unsigned char)source[end]) || source[end] == '#')) ++end;
    if (end >= length || source[end] != ';') return 0;
    if (source[1] == '#') {
        unsigned base = 10;
        size_t index = 2;
        if (index < end && (source[index] == 'x' || source[index] == 'X')) {
            base = 16; ++index;
        }
        if (index == end) return 0;
        uint32_t value = 0;
        for (; index < end; ++index) {
            unsigned char digit = (unsigned char)source[index];
            unsigned number = digit >= '0' && digit <= '9' ? digit - '0' :
                              digit >= 'a' && digit <= 'f' ? digit - 'a' + 10 :
                              digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : 99;
            if (number >= base || value > (0x10ffffu - number) / base) return 0;
            value = value * base + number;
        }
        *codepoint = value;
        return end + 1;
    }
    static const struct { const char *name; uint32_t value; } entities[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", 39},
        {"nbsp", 0xa0}, {"copy", 0xa9}, {"reg", 0xae}, {"deg", 0xb0},
        {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026},
        {"lsquo", 0x2018}, {"rsquo", 0x2019}, {"ldquo", 0x201c}, {"rdquo", 0x201d},
        {"bull", 0x2022}, {"trade", 0x2122}, {"euro", 0x20ac}
    };
    for (size_t index = 0; index < sizeof(entities)/sizeof(entities[0]); ++index)
        if (equals(source + 1, end - 1, entities[index].name)) {
            *codepoint = entities[index].value; return end + 1;
        }
    return 0;
}

/* Scan a single tag with quoted attribute support. Return length on an
 * unterminated tag, intentionally suppressing its ambiguous remainder. */
static size_t tag_end(const char *body, size_t length, size_t begin)
{
    char quote = 0;
    for (size_t index = begin; index < length; ++index) {
        char character = body[index];
        if (quote) { if (character == quote) quote = 0; }
        else if (character == '"' || character == 39) quote = character;
        else if (character == '>') return index + 1;
    }
    return length;
}

static size_t skip_element(const char *body, size_t length, size_t index,
                           const char *name, size_t name_length)
{
    /* Raw text is untrusted: only the matching end tag terminates the
     * suppressed region. Nested template/object etc. may lose text, which
     * is preferable to rendering executable markup as instructions. */
    for (; index < length; ++index) {
        if (body[index] != '<' || length - index < name_length + 3 ||
            body[index + 1] != '/' ||
            strncasecmp(body + index + 2, name, name_length)) continue;
        char after = body[index + 2 + name_length];
        if (after == '>' || after == '/' || isspace((unsigned char)after))
            return tag_end(body, length, index + 2 + name_length);
    }
    return length;
}

bool web_extract_page(const char *body, size_t length, bool html,
                      char *output, size_t capacity, bool *truncated)
{
    if (!body || !output || !capacity || !truncated) return false;
    WebText text = {.text = output, .capacity = capacity};
    static const char *const ignored[] = {
        "head", "script", "style", "template", "noscript", "iframe", "object",
        "svg", "math", "textarea", "select", "button", "title", "xmp", "noembed",
        "noframes", "plaintext"
    };
    static const char *const blocks[] = {
        "p", "div", "br", "hr", "li", "h1", "h2", "h3", "h4", "h5", "h6",
        "article", "section", "main", "header", "footer", "nav", "aside",
        "blockquote", "pre", "tr", "td", "th", "table", "ul", "ol", "dl", "dt", "dd"
    };
    for (size_t index = 0; index < length && !text.truncated;) {
        if (html && body[index] == '<' && index + 1 < length) {
            if (length - index >= 4 && !memcmp(body + index, "<!--", 4)) {
                index += 4;
                while (length - index >= 3 && memcmp(body + index, "-->", 3)) ++index;
                index = length - index >= 3 ? index + 3 : length;
                boundary(&text, 1);
                continue;
            }
            size_t name_start = index + 1;
            bool closing = body[name_start] == '/';
            if (closing) ++name_start;
            if (name_start < length && (body[name_start] == '!' || body[name_start] == '?')) {
                index = tag_end(body, length, name_start + 1);
                continue;
            }
            size_t name_end = name_start;
            while (name_end < length && (isalnum((unsigned char)body[name_end]) ||
                  body[name_end] == '-' || body[name_end] == ':')) ++name_end;
            if (name_end > name_start && isalpha((unsigned char)body[name_start])) {
                size_t name_length = name_end - name_start;
                bool block = one_of(body + name_start, name_length, blocks, sizeof(blocks)/sizeof(blocks[0]));
                bool suppress = !closing && one_of(body + name_start, name_length, ignored,
                                                    sizeof(ignored)/sizeof(ignored[0]));
                index = tag_end(body, length, name_end);
                if (suppress) {
                    index = skip_element(body, length, index, body + name_start, name_length);
                    boundary(&text, 1);
                } else if (block) boundary(&text, 2);
                continue;
            }
        }
        uint32_t codepoint = 0;
        size_t width = html && body[index] == '&' ? entity(body + index, length - index, &codepoint) : 0;
        if (!width) width = web_decode_utf8((const unsigned char *)body + index, length - index, &codepoint);
        if (!width) { boundary(&text, 1); ++index; continue; }
        /* HTML source formatting whitespace isn't necessarily a paragraph. */
        if (html && (codepoint == '\r' || codepoint == '\n' || codepoint == '\t')) codepoint = ' ';
        emit(&text, codepoint);
        index += width;
    }
    output[text.used] = 0;
    *truncated = text.truncated;
    return text.used != 0;
}
