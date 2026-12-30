/* AID optional scientific calculator. All request state belongs to the worker. */
#define _GNU_SOURCE
#include "calculator.h"
#include <ctype.h>
#include <float.h>
#include <json-c/json.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char calculator_help[] =
    "Usage: /calc <expression>\n"
    "Operators: + - * / % (remainder) ^ (power) ! (factorial), parentheses\n"
    "Power is right-associative; -2^2 = -4. Use explicit multiplication.\n"
    "Constants: pi tau e phi; decimal/scientific notation (1.2e-3).\n"
    "Functions: sqrt cbrt abs sin cos tan asin acos atan atan2 hypot\n"
    "           sinh cosh tanh asinh acosh atanh rad deg\n"
    "           ln log log10 log2 logbase exp exp2 expm1 log1p\n"
    "           floor ceil round trunc min max clamp pow mod fma erf erfc\n"
    "           fact comb perm gcd lcm\n"
    "Angles are radians; sin(rad(30)) gives 0.5; deg(asin(0.5)) gives 30.\n"
    "log is base 10; ln is natural; logbase(value,base).\n"
    "Examples: /calc sqrt(3^2+4^2); /calc comb(52,5)\n"
    "Real-valued numerical results, not symbolic or arbitrary precision.\n"
    "For units: /convert --help\n";

static bool copy_trimmed(char *destination, size_t capacity,
                         const char *source, size_t length)
{
    while (length && isspace((unsigned char)*source)) {
        ++source;
        --length;
    }
    while (length && isspace((unsigned char)source[length - 1]))
        --length;
    if (!length || length >= capacity)
        return false;
    for (size_t index = 0; index < length; ++index)
        if (iscntrl((unsigned char)source[index]) &&
            !isspace((unsigned char)source[index]))
            return false;
    memcpy(destination, source, length);
    destination[length] = '\0';
    return true;
}

static bool pop_token(const char *start, const char **end,
                      char *destination, size_t capacity)
{
    const char *cursor = *end;
    while (cursor > start && isspace((unsigned char)cursor[-1]))
        --cursor;
    const char *token_end = cursor;
    while (cursor > start && !isspace((unsigned char)cursor[-1]))
        --cursor;
    *end = cursor;
    return copy_trimmed(destination, capacity, cursor, (size_t)(token_end - cursor));
}

static bool parse_text(CalculatorContext *context, const char *start, bool conversion)
{
    const char *end = start + strlen(start);
    if (conversion) {
        if (!pop_token(start, &end, context->to_unit, sizeof(context->to_unit)) ||
            !pop_token(start, &end, context->from_unit, sizeof(context->from_unit)))
            return false;
        if (!strcmp(context->from_unit, "to") &&
            !pop_token(start, &end, context->from_unit, sizeof(context->from_unit)))
            return false;
    }
    return copy_trimmed(context->expression, sizeof(context->expression),
                        start, (size_t)(end - start));
}

static bool parse_structured(CalculatorContext *context, const char *input, bool conversion)
{
    size_t input_length = strlen(input);
    struct json_tokener *parser = json_tokener_new_ex(16);
    if (!parser)
        return false;
    json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
    struct json_object *arguments = json_tokener_parse_ex(parser, input, (int)input_length);
#if JSON_C_VERSION_NUM >= 0x000e00
    size_t consumed = json_tokener_get_parse_end(parser);
#else
    size_t consumed = (size_t)parser->char_offset;
#endif
    bool success = json_tokener_get_error(parser) == json_tokener_success &&
                   arguments && json_object_is_type(arguments, json_type_object);
    json_tokener_free(parser);
    while (consumed < input_length && isspace((unsigned char)input[consumed]))
        ++consumed;
    success = success && consumed == input_length;
    if (success) {
        json_object_object_foreach(arguments, name, value) {
            char *destination = NULL;
            size_t capacity = 0;
            if (!strcmp(name, "expression")) {
                destination = context->expression;
                capacity = sizeof(context->expression);
            } else if (conversion && !strcmp(name, "from")) {
                destination = context->from_unit;
                capacity = sizeof(context->from_unit);
            } else if (conversion && !strcmp(name, "to")) {
                destination = context->to_unit;
                capacity = sizeof(context->to_unit);
            }
            if (!destination || !json_object_is_type(value, json_type_string)) {
                success = false;
                break;
            }
            const char *source = json_object_get_string(value);
            size_t length = (size_t)json_object_get_string_len(value);
            if (!source || strlen(source) != length ||
                !copy_trimmed(destination, capacity, source, length)) {
                success = false;
                break;
            }
        }
    }
    if (arguments)
        json_object_put(arguments);
    return success && context->expression[0] &&
           (!conversion || (context->from_unit[0] && context->to_unit[0]));
}

static int write_output(CalculatorContext *context, bool success, const char *message)
{
    AIDPluginIO *io = context->io;
    int written;
    if (message)
        written = snprintf(io->output, io->output_capacity, "%s%s",
                           success ? "" : "Calculator: ", message);
    else if (context->to_unit[0])
        written = snprintf(io->output, io->output_capacity, "Result: %.*Lg %s",
                           LDBL_DIG, context->result, context->to_unit);
    else
        written = snprintf(io->output, io->output_capacity, "Result: %.*Lg",
                           LDBL_DIG, context->result);
    if (written < 0 || (size_t)written >= io->output_capacity) {
        io->output[0] = '\0';
        io->output_length = 0;
        return -1;
    }
    io->output_length = (size_t)written;
    return success ? 0 : -1;
}

static int run_calculation(AIDPluginIO *io, bool conversion)
{
    if (!io || io->struct_size < AID_PLUGIN_IO_AUTH_SIZE || !io->output || !io->output_capacity)
        return -1;
    io->output_length = 0;
    io->output[0] = '\0';
    CalculatorContext context = {.io = io};
    if (!io->input || io->input_length > AID_PLUGIN_MAX_INPUT ||
        strlen(io->input) != io->input_length)
        return write_output(&context, false, "invalid input length");

    const char *input = io->input;
    while (isspace((unsigned char)*input))
        ++input;
    if (!*input || !strcmp(input, "--help"))
        return write_output(&context, true, conversion ? calculator_units_help() : calculator_help);

    /* Do not change the daemon's process-global locale or another worker's. */
    locale_t numeric_locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
    if (!numeric_locale)
        return write_output(&context, false, "numeric locale unavailable");
    locale_t previous_locale = uselocale(numeric_locale);
    if (!previous_locale) {
        freelocale(numeric_locale);
        return write_output(&context, false, "unable to activate numeric locale");
    }

    bool success = *input == '{' ? parse_structured(&context, input, conversion) :
                                   parse_text(&context, input, conversion);
    if (!success)
        context.error = "invalid arguments or expression too long; see --help";
    else if (!calculator_evaluate(&context)) {
        context.error = context.parser.error;
        success = false;
    } else if (conversion)
        success = calculator_convert(&context);

    if (context.result == 0)
        context.result = 0.0L; /* Normalize negative zero for display. */
    int status = write_output(&context, success, context.error);
    uselocale(previous_locale);
    freelocale(numeric_locale);
    return status;
}

static int calculate(void *plugin_state, AIDPluginIO *io)
{
    (void)plugin_state;
    return run_calculation(io, false);
}

static int convert(void *plugin_state, AIDPluginIO *io)
{
    (void)plugin_state;
    return run_calculation(io, true);
}

static const AIDPluginOperation operations[] = {
    {
        .name = "calc",
        .command = "/calc",
        .description = "Scientific calculator: arithmetic, powers (^), roots, trig (radians), logs, factorial, combinatorics. /calc --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"expression\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":4096,"
            "\"description\":\"Real numerical expression, e.g. sqrt(3^2+4^2), sin(rad(30)), comb(52,5), ln(e)\"}},"
            "\"required\":[\"expression\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = calculate
    },
    {
        .name = "convert",
        .command = "/convert",
        .description = "Offline unit conversion: length, area, mass, speed, time, volume, temperature, pressure, energy, power, angle, data, frequency. /convert --help",
        .parameters_json = "{\"type\":\"object\",\"properties\":{"
            "\"expression\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":4096,\"description\":\"Number or calculator expression\"},"
            "\"from\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":16,\"description\":\"Case-sensitive source unit, e.g. km, mi, kg, lb, C, F, K, GiB, MiB, mph, hp, kW, psi, bar\"},"
            "\"to\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":16,\"description\":\"Case-sensitive target unit of the same dimension\"}},"
            "\"required\":[\"expression\",\"from\",\"to\"],\"additionalProperties\":false}",
        .flags = AID_PLUGIN_USER_CALLABLE | AID_PLUGIN_AI_CALLABLE | AID_PLUGIN_AI_JSON_INPUT,
        .execute = convert
    }
};

static const AIDPluginDescriptor descriptor = {
    .abi_version = AID_PLUGIN_ABI_VERSION,
    .struct_size = sizeof(AIDPluginDescriptor),
    .name = "calculator",
    .version = CALCULATOR_VERSION,
    .description = "Offline scientific mathematics and unit conversion",
    .operations = operations,
    .operation_count = sizeof(operations) / sizeof(operations[0])
};

__attribute__((visibility("default")))
const AIDPluginDescriptor *aid_plugin_get_descriptor(void)
{
    return &descriptor;
}
