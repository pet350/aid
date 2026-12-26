/* Bounded recursive-descent parser. No shell, scripts, or process execution.
 *
 * sum        = product (('+' | '-') product)*
 * product    = unary (('*' | '/' | '%') unary)*
 * unary      = ('+' | '-') unary | power
 * power      = postfix ('^' unary)?
 * postfix    = primary ('!')*
 * primary    = decimal | constant | function '(' sum (',' sum)* ')' | '(' sum ')'
 */
#include "calculator.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool fail(CalculatorParser *parser, const char *message)
{
    if (!parser->error)
        parser->error = message;
    return false;
}

static bool spend_work(CalculatorParser *parser)
{
    if (parser->work >= CALCULATOR_WORK_MAX)
        return fail(parser, "calculation work limit exceeded");
    ++parser->work;
    return true;
}

static bool finite_result(CalculatorParser *parser, long double value, long double *result)
{
    if (!isfinite(value))
        return fail(parser, "result outside numeric range or domain");
    *result = value;
    return true;
}

static void skip_space(CalculatorParser *parser)
{
    while (isspace((unsigned char)*parser->cursor))
        ++parser->cursor;
}

static bool take(CalculatorParser *parser, char symbol)
{
    skip_space(parser);
    if (*parser->cursor != symbol)
        return false;
    ++parser->cursor;
    return true;
}

static bool digit(char value)
{
    return value >= '0' && value <= '9';
}

static bool identifier_start(char value)
{
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

static bool parse_decimal(CalculatorParser *parser, long double *result)
{
    const char *start = parser->cursor;
    const char *end = start;
    bool has_digit = false;
    while (digit(*end)) {
        has_digit = true;
        ++end;
    }
    if (*end == '.') {
        ++end;
        while (digit(*end)) {
            has_digit = true;
            ++end;
        }
    }
    if (!has_digit)
        return fail(parser, "expected a number");
    if (*end == 'e' || *end == 'E') {
        ++end;
        if (*end == '+' || *end == '-')
            ++end;
        if (!digit(*end))
            return fail(parser, "invalid scientific exponent");
        while (digit(*end))
            ++end;
    }
    char *converted_end = NULL;
    errno = 0;
    long double value = strtold(start, &converted_end);
    if (converted_end != end || errno == ERANGE || !isfinite(value))
        return fail(parser, "number outside numeric range or invalid decimal");
    parser->cursor = end;
    return finite_result(parser, value, result);
}

static bool small_integer(long double value, uint64_t maximum, uint64_t *result)
{
    if (!isfinite(value) || value < 0 || value > (long double)maximum ||
        truncl(value) != value)
        return false;
    *result = (uint64_t)value;
    return true;
}

static bool factorial(CalculatorParser *parser, long double value, long double *result)
{
    uint64_t count;
    if (!small_integer(value, 10000, &count))
        return fail(parser, "factorial requires an integer from 0 to 10000");
    long double product = 1;
    for (uint64_t index = 2; index <= count; ++index) {
        if (!spend_work(parser) || !finite_result(parser, product * index, &product))
            return false;
    }
    *result = product;
    return true;
}

static bool combinations(CalculatorParser *parser, long double total, long double selected,
                         bool permutation, long double *result)
{
    uint64_t count, choose;
    if (!small_integer(total, 10000, &count) ||
        !small_integer(selected, 10000, &choose) || choose > count)
        return fail(parser, "comb/perm require integers with 0 <= k <= n <= 10000");
    if (!permutation && choose > count - choose)
        choose = count - choose;
    long double product = 1;
    for (uint64_t index = 1; index <= choose; ++index) {
        if (!spend_work(parser))
            return false;
        /* Avoid a needless overflow before dividing the next term. */
        long double factor = (long double)(count - choose + index);
        if (!permutation)
            factor /= (long double)index;
        if (!finite_result(parser, product * factor, &product))
            return false;
    }
    *result = product;
    return true;
}

static bool gcd_lcm(CalculatorParser *parser, long double left, long double right,
                    bool want_lcm, long double *result)
{
    uint64_t first, second;
    if (!small_integer(left, UINT64_C(1000000000000), &first) ||
        !small_integer(right, UINT64_C(1000000000000), &second))
        return fail(parser, "gcd/lcm require nonnegative integers <= 1000000000000");
    uint64_t original_first = first;
    uint64_t original_second = second;
    while (second) {
        if (!spend_work(parser))
            return false;
        uint64_t remainder = first % second;
        first = second;
        second = remainder;
    }
    if (!want_lcm)
        *result = (long double)first;
    else if (!first)
        *result = 0;
    else
        *result = (long double)(original_first / first) * original_second;
    return true;
}

typedef struct {
    const char *name;
    long double (*function)(long double);
} UnaryFunction;

typedef struct {
    const char *name;
    long double (*function)(long double, long double);
} BinaryFunction;

static long double degrees(long double radians)
{
    return radians * 180.0L / acosl(-1.0L);
}

static long double radians(long double degrees_value)
{
    return degrees_value * acosl(-1.0L) / 180.0L;
}

static const UnaryFunction unary_functions[] = {
    {"sqrt", sqrtl}, {"cbrt", cbrtl}, {"abs", fabsl},
    {"sin", sinl}, {"cos", cosl}, {"tan", tanl},
    {"asin", asinl}, {"acos", acosl}, {"atan", atanl},
    {"sinh", sinhl}, {"cosh", coshl}, {"tanh", tanhl},
    {"asinh", asinhl}, {"acosh", acoshl}, {"atanh", atanhl},
    {"ln", logl}, {"log", log10l}, {"log10", log10l}, {"log2", log2l},
    {"exp", expl}, {"exp2", exp2l}, {"expm1", expm1l}, {"log1p", log1pl},
    {"floor", floorl}, {"ceil", ceill}, {"round", roundl}, {"trunc", truncl},
    {"deg", degrees}, {"rad", radians}, {"erf", erfl}, {"erfc", erfcl}
};

static const BinaryFunction binary_functions[] = {
    {"pow", powl}, {"hypot", hypotl}, {"atan2", atan2l},
    {"min", fminl}, {"max", fmaxl}, {"mod", fmodl}
};

static bool math_result(CalculatorParser *parser, long double value, long double *result)
{
    if (errno == EDOM)
        return fail(parser, "function domain error");
    if (errno == ERANGE)
        return fail(parser, "function result outside numeric range");
    return finite_result(parser, value, result);
}

static bool evaluate_function(CalculatorParser *parser, const char *name,
                              const long double *arguments, size_t argument_count,
                              long double *result)
{
    if (!spend_work(parser))
        return false;
    for (size_t index = 0; index < sizeof(unary_functions) / sizeof(unary_functions[0]); ++index) {
        if (strcmp(name, unary_functions[index].name))
            continue;
        if (argument_count != 1)
            return fail(parser, "function expects one argument");
        errno = 0;
        return math_result(parser, unary_functions[index].function(arguments[0]), result);
    }
    for (size_t index = 0; index < sizeof(binary_functions) / sizeof(binary_functions[0]); ++index) {
        if (strcmp(name, binary_functions[index].name))
            continue;
        if (argument_count != 2)
            return fail(parser, "function expects two arguments");
        errno = 0;
        return math_result(parser, binary_functions[index].function(arguments[0], arguments[1]), result);
    }
    if (!strcmp(name, "fact")) {
        if (argument_count != 1)
            return fail(parser, "fact expects one argument");
        return factorial(parser, arguments[0], result);
    }
    if (!strcmp(name, "comb") || !strcmp(name, "perm")) {
        if (argument_count != 2)
            return fail(parser, "comb/perm expect two arguments");
        return combinations(parser, arguments[0], arguments[1], !strcmp(name, "perm"), result);
    }
    if (!strcmp(name, "gcd") || !strcmp(name, "lcm")) {
        if (argument_count != 2)
            return fail(parser, "gcd/lcm expect two arguments");
        return gcd_lcm(parser, arguments[0], arguments[1], !strcmp(name, "lcm"), result);
    }
    if (!strcmp(name, "logbase")) {
        if (argument_count != 2)
            return fail(parser, "logbase expects two arguments");
        if (arguments[0] <= 0 || arguments[1] <= 0 || arguments[1] == 1)
            return fail(parser, "logbase requires positive number and positive base != 1");
        return finite_result(parser, logl(arguments[0]) / logl(arguments[1]), result);
    }
    if (!strcmp(name, "clamp") || !strcmp(name, "fma")) {
        if (argument_count != 3)
            return fail(parser, "function expects three arguments");
        if (!strcmp(name, "clamp")) {
            if (arguments[1] > arguments[2])
                return fail(parser, "clamp minimum exceeds maximum");
            return finite_result(parser, fminl(fmaxl(arguments[0], arguments[1]), arguments[2]), result);
        }
        errno = 0;
        return math_result(parser, fmal(arguments[0], arguments[1], arguments[2]), result);
    }
    return fail(parser, "unknown function");
}

static bool parse_sum(CalculatorParser *parser, long double *result);
static bool parse_unary(CalculatorParser *parser, long double *result);

static bool parse_primary(CalculatorParser *parser, long double *result)
{
    if (!spend_work(parser))
        return false;
    skip_space(parser);
    if (take(parser, '(')) {
        if (!parse_sum(parser, result))
            return false;
        return take(parser, ')') || fail(parser, "expected closing parenthesis");
    }
    if (digit(*parser->cursor) || *parser->cursor == '.')
        return parse_decimal(parser, result);
    if (!identifier_start(*parser->cursor))
        return fail(parser, "expected number, constant, function or parenthesis");

    const char *start = parser->cursor;
    while (identifier_start(*parser->cursor) || digit(*parser->cursor) ||
           *parser->cursor == '_')
        ++parser->cursor;
    size_t length = (size_t)(parser->cursor - start);
    char name[32];
    if (length >= sizeof(name))
        return fail(parser, "identifier too long");
    memcpy(name, start, length);
    name[length] = '\0';

    if (take(parser, '(')) {
        long double arguments[3];
        size_t argument_count = 0;
        if (!take(parser, ')')) {
            do {
                if (argument_count == sizeof(arguments) / sizeof(arguments[0]))
                    return fail(parser, "too many function arguments");
                if (!parse_sum(parser, &arguments[argument_count]))
                    return false;
                ++argument_count;
            } while (take(parser, ','));
            if (!take(parser, ')'))
                return fail(parser, "expected closing parenthesis");
        }
        return evaluate_function(parser, name, arguments, argument_count, result);
    }

    if (!strcmp(name, "pi"))
        *result = acosl(-1.0L);
    else if (!strcmp(name, "tau"))
        *result = 2.0L * acosl(-1.0L);
    else if (!strcmp(name, "e"))
        *result = expl(1.0L);
    else if (!strcmp(name, "phi"))
        *result = (1.0L + sqrtl(5.0L)) / 2.0L;
    else
        return fail(parser, "unknown constant");
    return true;
}

static bool parse_power(CalculatorParser *parser, long double *result)
{
    if (!parse_primary(parser, result))
        return false;
    while (take(parser, '!')) {
        if (!spend_work(parser) || !factorial(parser, *result, result))
            return false;
    }
    if (take(parser, '^')) {
        long double exponent;
        if (!parse_unary(parser, &exponent))
            return false;
        errno = 0;
        return math_result(parser, powl(*result, exponent), result);
    }
    return true;
}

static bool parse_unary(CalculatorParser *parser, long double *result)
{
    if (parser->depth >= CALCULATOR_DEPTH_MAX)
        return fail(parser, "expression nesting limit exceeded");
    if (!spend_work(parser))
        return false;
    ++parser->depth;
    bool success;
    if (take(parser, '+'))
        success = parse_unary(parser, result);
    else if (take(parser, '-')) {
        success = parse_unary(parser, result);
        if (success)
            *result = -*result;
    } else
        success = parse_power(parser, result);
    --parser->depth;
    return success;
}

static bool parse_product(CalculatorParser *parser, long double *result)
{
    if (!parse_unary(parser, result))
        return false;
    for (;;) {
        skip_space(parser);
        char operation = *parser->cursor;
        if (operation != '*' && operation != '/' && operation != '%')
            return true;
        ++parser->cursor;
        long double right;
        if (!parse_unary(parser, &right) || !spend_work(parser))
            return false;
        if (operation != '*' && right == 0)
            return fail(parser, "division or remainder by zero");
        long double value = operation == '*' ? *result * right :
                            operation == '/' ? *result / right : fmodl(*result, right);
        if (!finite_result(parser, value, result))
            return false;
    }
}

static bool parse_sum(CalculatorParser *parser, long double *result)
{
    if (!parse_product(parser, result))
        return false;
    for (;;) {
        skip_space(parser);
        char operation = *parser->cursor;
        if (operation != '+' && operation != '-')
            return true;
        ++parser->cursor;
        long double right;
        if (!parse_product(parser, &right) || !spend_work(parser))
            return false;
        if (!finite_result(parser, operation == '+' ? *result + right : *result - right, result))
            return false;
    }
}

bool calculator_evaluate(CalculatorContext *context)
{
    context->parser = (CalculatorParser){
        .expression = context->expression,
        .cursor = context->expression
    };
    CalculatorParser *parser = &context->parser;
    if (!parse_sum(parser, &context->result))
        return false;
    skip_space(parser);
    if (*parser->cursor)
        return fail(parser, "unexpected trailing input; use explicit multiplication");
    return finite_result(parser, context->result, &context->result);
}
