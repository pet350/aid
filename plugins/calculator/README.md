# Scientific calculator plugin (0.1.0)

An optional native AID ABI 1 module with two operations: `/calc` and
`/convert`. Written in C11, calculator.so performs all calculations locally;
no API key, external service, executable, Python runtime or additional worker
thread is needed. The daemon already uses json-c; the only additional
calculator link dependency is libm. The parser accepts only its mathematical
grammar, never shell commands, code, files, variables or assignments.

## Build and install

From the AID repository root, on a system using /usr:

```sh
make -j"$(nproc)" PREFIX=/usr plugin-calculator
make PREFIX=/usr PYTHON=python3.11 test-calculator
sudo make PREFIX=/usr install-calculator-plugin
sudo systemctl restart aid
```

Use an available Python version for testing, not necessarily 3.11.
If AID has no other plugins installed, enable native plugins in the global
section of /etc/aid/aid.conf:

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
ai_tools_enabled=true
```

The last setting is only necessary for automatic tool calls. Manual commands
do not contact the AI provider, incur API quota or require elevated mode.
To build all optional modules use `make plugins`; normal `make install`
does not install optional .so modules. Restart AID after changing modules.
Use the same PREFIX and PLUGIN_DIR as your installed daemon.

## Mathematical expressions

```text
AID> /calc --help
AID> /calc 2^3^2
Result: 512
AID> /calc sqrt(3^2+4^2)
Result: 5
AID> /calc sin(rad(30))
Result: 0.5
AID> /calc comb(52,5)
Result: 2598960
AID> /calc 20!
Result: 2.43290200817664e+18
```

Numbers are decimal, optionally with scientific notation (1.2e-3).
Functions and constants are case-sensitive. Decimal points are literal
periods, irrespective of locale. Use explicit multiplication, e.g. 2*pi.
Power is right-associative: 2^3^2 = 512. Unary minus has lower precedence
than power: -2^2 = -4; (-2)^2 = 4. Factorial binds before power.
Percent is the remainder operator, not a percentage shortcut (use 15/100
for 15 percent). Expressions are real-valued.

| Operation | Syntax |
|---|---|
| Arithmetic | +, -, *, /, %, ^, !, parentheses |
| Constants | pi, tau, e, phi |
| Basic and roots | abs(x), sqrt(x), cbrt(x), pow(x,y), hypot(x,y) |
| Trigonometry (radians) | sin, cos, tan, asin, acos, atan, atan2(y,x) |
| Angle conversion | rad(degrees), deg(radians) |
| Hyperbolic | sinh, cosh, tanh, asinh, acosh, atanh |
| Logs | ln(x), log(x), log10(x), log2(x), logbase(x,base), log1p(x) |
| Exponential | exp(x), exp2(x), expm1(x) |
| Rounding | floor, ceil, round, trunc |
| Other | min(x,y), max(x,y), clamp(x,low,high), mod(x,y), fma(x,y,z) |
| Error function | erf(x), erfc(x) |
| Combinatorics | fact(n), comb(n,k), perm(n,k), gcd(n,m), lcm(n,m) |

`round` rounds halfway cases away from zero. `mod` and `%` return the
floating-point remainder with the sign of the dividend. `fma` computes
x*y+z with one fused rounding where supported. `fact`/comb/perm require
nonnegative integer arguments at most 10000; the platform's numerical
range may impose a lower limit. gcd/lcm accept nonnegative integers up to
10^12. `0!` and comb(n,0) equal 1.

## Unit conversion

Use `/convert <expression> <source> to <target>` (the word "to" is optional).
Expression may contain spaces. Exact names are case-sensitive.

```text
AID> /convert 100 km to mi
AID> /convert (5+3) GiB to MiB
Result: 8192 MiB
AID> /convert 100 C to F
AID> /convert 350 hp to kW
AID> /convert 60 mph to m/s
AID> /convert --help
```

| Dimension | Units |
|---|---|
| Length | mm cm m km in ft yd mi nmi |
| Area | cm2 m2 km2 in2 ft2 yd2 acre ha mi2 |
| Mass | mg g kg t oz lb ton_us |
| Time | ms s min h day week |
| Speed | m/s km/h mph ft/s kn |
| Volume | mL L m3 gal qt pt cup floz gal_uk |
| Temperature | C F K |
| Pressure | Pa kPa MPa bar atm psi mmHg |
| Energy | J kJ cal kcal Wh kWh BTU |
| Power | W kW MW hp |
| Angle | rad deg turn |
| Data | bit B kB MB GB TB KiB MiB GiB TiB |
| Frequency | Hz kHz MHz GHz |

US liquid volume is used unless gal_uk is specified. The cup is 8 US fluid
ounces, hp is mechanical horsepower, BTU is the international table BTU,
cal is the thermochemical calorie, t is the metric tonne, ton_us is the
US short ton. Data units distinguish decimal (GB) from binary (GiB).
Temperature conversions are absolute values, not temperature differences;
values below absolute zero are rejected. No currency or network lookups.

## Automatic AI tools

With a tool-capable model and ai_tools_enabled=true, the existing AID
tool adapter advertises both operations:

```json
{"expression":"comb(52,5)"}
```

```json
{"expression":"350","from":"hp","to":"kW"}
```

The model can use a calculator result during an ordinary conversation,
e.g. "Calculate the displacement in cubic inches of an eight-cylinder engine
with a 3.875-inch bore and 3-inch stroke." AID executes a validated expression
rather than relying on mental arithmetic by the model. The provider still
chooses whether to call a tool, and automatic conversations consume the
usual AI API quota. Manual commands are entirely offline.

## Accuracy and bounds

C long double is used with libm; output is formatted with LDBL_DIG
significant decimal digits (often 18 on x86-64 Linux, but architecture
dependent). Floating-point rounding, cancellation, and range limits apply.
For example, sin(pi) may be a tiny nonzero number. This is not a computer
algebra system, arbitrary-precision arithmetic, exact integer calculator
or equation solver. No complex numbers, symbolic calculus or matrices in
this initial version. Domain errors, invalid syntax, nonfinite results and
division by zero return explicit errors. Extremely small arithmetic results
can underflow or round to zero. Intermediate overflow can be rejected even
when a rearranged expression would be representable.

Expressions are limited to 4096 bytes, nesting to 64 levels and parser/loop
work to 50,000 steps. JSON accepts only the fields declared for each
operation. State and numeric locale are request-local, so concurrent calls
share no mutable calculator data. Both callbacks execute synchronously
on their current session worker.

## Tests and source

`make test-calculator` exercises the compiled .so directly through ABI 1
and (when WITH_PLUGINS=1) through actual UDP daemon commands and automatic
Gemini calls against a loopback fixture. It checks operator precedence,
functions, conversions, range and syntax failures, work and nesting bounds,
concurrency, provider-free manual use, and multiple automatic tool calls.
`make WITH_PLUGINS=0 test-calculator` runs the standalone module tests only.

- calculator.h — request context and bounds
- calculator.c — native plugin descriptor, parsing/tool entry points and output
- calculator_eval.c — bounded recursive-descent expression evaluator
- calculator_units.c — dimension-checked conversions
