/* Offline unit conversions. All scale factors use a common base per dimension. */
#include "calculator.h"
#include <math.h>
#include <string.h>

typedef enum {
    LENGTH, AREA, MASS, TIME, SPEED, VOLUME, TEMPERATURE,
    PRESSURE, ENERGY, POWER, ANGLE, DATA, FREQUENCY
} UnitDimension;

typedef struct {
    const char *name;
    UnitDimension dimension;
    long double scale;
    long double offset; /* Applied to input before multiplying (temperature). */
} CalculatorUnit;

#define UNIT(name, dimension, scale) {name, dimension, scale, 0.0L}
static const CalculatorUnit units[] = {
    UNIT("mm", LENGTH, 0.001L), UNIT("cm", LENGTH, 0.01L),
    UNIT("m", LENGTH, 1.0L), UNIT("km", LENGTH, 1000.0L),
    UNIT("in", LENGTH, 0.0254L), UNIT("ft", LENGTH, 0.3048L),
    UNIT("yd", LENGTH, 0.9144L), UNIT("mi", LENGTH, 1609.344L),
    UNIT("nmi", LENGTH, 1852.0L),
    UNIT("cm2", AREA, 0.0001L), UNIT("m2", AREA, 1.0L),
    UNIT("km2", AREA, 1000000.0L), UNIT("in2", AREA, 0.00064516L),
    UNIT("ft2", AREA, 0.09290304L), UNIT("yd2", AREA, 0.83612736L),
    UNIT("acre", AREA, 4046.8564224L), UNIT("ha", AREA, 10000.0L),
    UNIT("mi2", AREA, 2589988.110336L),
    UNIT("mg", MASS, 0.000001L), UNIT("g", MASS, 0.001L),
    UNIT("kg", MASS, 1.0L), UNIT("t", MASS, 1000.0L),
    UNIT("oz", MASS, 0.028349523125L), UNIT("lb", MASS, 0.45359237L),
    UNIT("ton_us", MASS, 907.18474L),
    UNIT("ms", TIME, 0.001L), UNIT("s", TIME, 1.0L),
    UNIT("min", TIME, 60.0L), UNIT("h", TIME, 3600.0L),
    UNIT("day", TIME, 86400.0L), UNIT("week", TIME, 604800.0L),
    UNIT("m/s", SPEED, 1.0L), UNIT("km/h", SPEED, 1000.0L / 3600.0L),
    UNIT("mph", SPEED, 0.44704L), UNIT("ft/s", SPEED, 0.3048L),
    UNIT("kn", SPEED, 1852.0L / 3600.0L),
    UNIT("mL", VOLUME, 0.001L), UNIT("L", VOLUME, 1.0L),
    UNIT("m3", VOLUME, 1000.0L), UNIT("gal", VOLUME, 3.785411784L),
    UNIT("qt", VOLUME, 0.946352946L), UNIT("pt", VOLUME, 0.473176473L),
    UNIT("cup", VOLUME, 0.2365882365L), UNIT("floz", VOLUME, 0.0295735295625L),
    UNIT("gal_uk", VOLUME, 4.54609L),
    {"C", TEMPERATURE, 1.0L, 273.15L},
    {"F", TEMPERATURE, 5.0L / 9.0L, 459.67L},
    {"K", TEMPERATURE, 1.0L, 0.0L},
    UNIT("Pa", PRESSURE, 1.0L), UNIT("kPa", PRESSURE, 1000.0L),
    UNIT("MPa", PRESSURE, 1000000.0L), UNIT("bar", PRESSURE, 100000.0L),
    UNIT("atm", PRESSURE, 101325.0L), UNIT("psi", PRESSURE, 6894.757293168L),
    UNIT("mmHg", PRESSURE, 133.322387415L),
    UNIT("J", ENERGY, 1.0L), UNIT("kJ", ENERGY, 1000.0L),
    UNIT("cal", ENERGY, 4.184L), UNIT("kcal", ENERGY, 4184.0L),
    UNIT("Wh", ENERGY, 3600.0L), UNIT("kWh", ENERGY, 3600000.0L),
    UNIT("BTU", ENERGY, 1055.05585262L),
    UNIT("W", POWER, 1.0L), UNIT("kW", POWER, 1000.0L),
    UNIT("MW", POWER, 1000000.0L), UNIT("hp", POWER, 745.69987158227022L),
    UNIT("rad", ANGLE, 1.0L),
    UNIT("deg", ANGLE, 3.141592653589793238462643383279502884L / 180.0L),
    UNIT("turn", ANGLE, 6.283185307179586476925286766559005768L),
    UNIT("bit", DATA, 0.125L), UNIT("B", DATA, 1.0L),
    UNIT("kB", DATA, 1000.0L), UNIT("MB", DATA, 1000000.0L),
    UNIT("GB", DATA, 1000000000.0L), UNIT("TB", DATA, 1000000000000.0L),
    UNIT("KiB", DATA, 1024.0L), UNIT("MiB", DATA, 1048576.0L),
    UNIT("GiB", DATA, 1073741824.0L), UNIT("TiB", DATA, 1099511627776.0L),
    UNIT("Hz", FREQUENCY, 1.0L), UNIT("kHz", FREQUENCY, 1000.0L),
    UNIT("MHz", FREQUENCY, 1000000.0L), UNIT("GHz", FREQUENCY, 1000000000.0L)
};
#undef UNIT

static const CalculatorUnit *find_unit(const char *name)
{
    for (size_t index = 0; index < sizeof(units) / sizeof(units[0]); ++index)
        if (!strcmp(units[index].name, name))
            return &units[index];
    return NULL;
}

bool calculator_convert(CalculatorContext *context)
{
    const CalculatorUnit *source = find_unit(context->from_unit);
    const CalculatorUnit *destination = find_unit(context->to_unit);
    if (!source || !destination) {
        context->error = "unknown unit; use /convert --help (units are case-sensitive)";
        return false;
    }
    if (source->dimension != destination->dimension) {
        context->error = "incompatible unit dimensions";
        return false;
    }
    long double value = context->result;
    if (source->dimension == TEMPERATURE) {
        long double kelvin = (value + source->offset) * source->scale;
        if (kelvin < 0) {
            context->error = "temperature below absolute zero";
            return false;
        }
        if (source != destination)
            value = kelvin / destination->scale - destination->offset;
    } else if (source != destination) {
        value *= source->scale / destination->scale;
    }
    if (!isfinite(value)) {
        context->error = "conversion outside numeric range";
        return false;
    }
    context->result = value;
    return true;
}

const char *calculator_units_help(void)
{
    return "Usage: /convert <expression> <unit> to <unit>\n"
           "Examples: /convert 100 km to mi; /convert (5 + 3) GiB to MiB\n"
           "Units are case-sensitive; US customary unless specified.\n"
           "Length: mm cm m km in ft yd mi nmi\n"
           "Area: cm2 m2 km2 in2 ft2 yd2 acre ha mi2\n"
           "Mass: mg g kg t oz lb ton_us\n"
           "Time: ms s min h day week\n"
           "Speed: m/s km/h mph ft/s kn\n"
           "Volume: mL L m3 gal qt pt cup floz gal_uk\n"
           "Temperature: C F K (absolute temperatures)\n"
           "Pressure: Pa kPa MPa bar atm psi mmHg\n"
           "Energy: J kJ cal kcal Wh kWh BTU\n"
           "Power: W kW MW hp (mechanical horsepower)\n"
           "Angle: rad deg turn\n"
           "Data: bit B kB MB GB TB KiB MiB GiB TiB\n"
           "Frequency: Hz kHz MHz GHz\n";
}
