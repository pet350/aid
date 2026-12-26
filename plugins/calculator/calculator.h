/* AID optional scientific calculator, native ABI 1. */
#ifndef AID_CALCULATOR_H
#define AID_CALCULATOR_H

#include "aid_plugin.h"
#include <stdbool.h>
#include <stddef.h>

#define CALCULATOR_VERSION "0.1.0"
#define CALCULATOR_EXPRESSION_MAX 4096u
#define CALCULATOR_UNIT_MAX 16u
#define CALCULATOR_DEPTH_MAX 64u
#define CALCULATOR_WORK_MAX 50000u

typedef struct {
    const char *expression;
    const char *cursor;
    const char *error;
    unsigned int depth;
    unsigned int work;
} CalculatorParser;

typedef struct {
    AIDPluginIO *io;
    CalculatorParser parser;
    char expression[CALCULATOR_EXPRESSION_MAX + 1];
    char from_unit[CALCULATOR_UNIT_MAX + 1];
    char to_unit[CALCULATOR_UNIT_MAX + 1];
    long double result;
    const char *error;
} CalculatorContext;

bool calculator_evaluate(CalculatorContext *context);
bool calculator_convert(CalculatorContext *context);
const char *calculator_units_help(void);

#endif
