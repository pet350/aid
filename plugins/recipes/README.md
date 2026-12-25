# Recipes plugin (0.1.0)

Optional native AID ABI 1 module. Search a local recipe library, retrieve a recipe
by ID, scale ingredient quantities by serving count, and optionally convert
US volume and mass to metric. Both operations are available as manual commands
and automatic AI tools. No external API, network lookup, database, or API key
is needed. Only libc and the daemon's existing json-c library are used.

## Build and install

From the AID repository root, for a /usr installation:

```sh
make -j"$(nproc)" PREFIX=/usr plugin-recipes
make PREFIX=/usr PYTHON=python3.11 test-recipes
sudo make PREFIX=/usr install-recipes-plugin
sudo systemctl restart aid
```

Use any supported Python version for tests. Python is not required at runtime
or when building the module. The installer places recipes.so in PLUGIN_DIR
and the editable example in PREFIX/share/aid/recipes.example.json.
It does not change aid.conf or install a custom library. The ordinary
`make install` does not install optional modules. Use the same PREFIX and
PLUGIN_DIR as the daemon and restart after adding/replacing a module.

AID needs native plugin support compiled in (the default WITH_PLUGINS=1).
In the global section of /etc/aid/aid.conf:

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
ai_tools_enabled=true
```

The last setting is only needed for automatic AI tool calls. Direct commands
never contact the provider. The plugin works at the normal AID> prompt.

## Commands

```text
AID> /recipes --help
AID> /recipes
AID> /recipes chicken rice
AID> /recipes breakfast
AID> /recipes beans paprika
AID> /recipe --help
AID> /recipe chicken-rice-skillet
AID> /recipe chicken-rice-skillet --servings 8
AID> /recipe lemon-garlic-pasta --servings 6 --metric
```

Search is ASCII case-insensitive, with each space-separated substring matched
against the ID, title, summary, tags or ingredient names. The first 12 matches
in library order are shown; refine the search if more exist. Search is not
fuzzy matching, semantic ranking, nutritional analysis or allergy filtering.

The recipe command requires an exact ID. Servings range from 1 to 100. The
original serving count is used by default. Numerical ingredient quantities
are multiplied by desired/original servings; null quantities are left as
"as needed". Noninteger quantities remain decimals. Time and instructions
are not scaled: equipment, cooking time, heating, seasoning and ingredient
rounding may need adjustment.

Metric output converts known US liquid-volume abbreviations (tsp, tbsp, cup,
floz, pt, qt and gal) and mass abbreviations (oz, lb) into mL, L or g.
The converted quantities are approximate; other units and counts remain
unchanged. No volume-to-weight conversion is attempted, since that depends
on the specific ingredient's density. The input oz means weight; use floz
for US fluid volume. Temperatures in preparation text remain unchanged.

## Built-in starter library

A new module contains eight original example recipes, with no configuration:

- Lemon garlic pasta
- Black bean and tomato chili
- Chicken and rice skillet (fully cooked chicken and rice)
- Buttermilk pancakes
- Tomato basil soup
- Chickpea cucumber salad
- Sesame vegetable stir-fry
- Apple cinnamon oatmeal

These are simple starting examples, not an exhaustive cookbook or a live
recipe service. The search tags are descriptive only: verify ingredients
and dietary needs yourself, especially when using substitutions. The recipes
are not a substitute for safe kitchen practices.

## Custom recipe library

To use your own library, copy the installed example and edit it:

```sh
sudo install -m640 /usr/share/aid/recipes.example.json /etc/aid/recipes.json
sudoedit /etc/aid/recipes.json
sudo systemctl edit aid
```

Add this to the systemd drop-in:

```ini
[Service]
Environment=AID_RECIPES_FILE=/etc/aid/recipes.json
```

Restart:

```sh
sudo systemctl daemon-reload
sudo systemctl restart aid
```

The file must be readable by the daemon, owned by root or its effective user,
not group/world-writable, and a regular file (not a symlink, pipe or device).
Use trusted parent directories. When using a non-root daemon, grant it
read access through a restricted group or other appropriate permissions.
The setting is a startup environment variable, not an aid.conf key.
The custom file **replaces** the built-in starter library, rather than
merging it. Remove the environment setting and restart to restore built-ins.
Changes are read only on restart; a malformed or inaccessible custom file
causes plugin initialization to fail (no silent fallback). AID logs the
failure and keeps running without the module.

The top-level object has one key, recipes, whose value is an array:

```json
{
  "recipes": [
    {
      "id": "herb-roasted-potatoes",
      "title": "Herb-roasted potatoes",
      "summary": "Golden potatoes tossed with olive oil and herbs.",
      "servings": 4,
      "minutes": 45,
      "tags": ["potato", "side"],
      "ingredients": [
        {"name": "small potatoes, cut into wedges", "quantity": 2, "unit": "lb"},
        {"name": "olive oil", "quantity": 3, "unit": "tbsp"},
        {"name": "salt and pepper", "quantity": null, "unit": ""}
      ],
      "steps": [
        "Preheat oven to 425 F. Toss potatoes with oil and seasoning.",
        "Roast in one layer until golden and tender, turning once."
      ]
    }
  ]
}
```

Each recipe must have exactly those eight keys; each ingredient has exactly
name, quantity and unit. All text fields use printable ASCII in this initial
version (no terminal escape codes or line breaks). Use unique lower-case IDs
with letters, digits and internal hyphens, at most 48 characters. Limits:

| Field | Limit |
|---|---|
| File size | 256 KiB |
| Recipe count | 1–128 |
| Title / summary | 96 / 160 characters |
| Servings / original time | 1–100 / 1–1440 minutes |
| Tags | 0–8, each 1–24 characters |
| Ingredients | 1–24, name 1–80 characters, unit 0–16 |
| Quantity | 0.000001–100000, or null with empty unit |
| Directions | 1–12 steps, each 1–240 characters |

Use an empty unit for counts (e.g. two eggs); use null quantity and an empty
unit for seasoning or other unmeasured ingredients. Quantity is a JSON
number: use 0.5 rather than "1/2". Unknown units display unchanged.

## AI tools

The automatic tool schemas describe two calls:

```json
{"query":"chicken rice"}
```

```json
{"id":"chicken-rice-skillet","servings":8,"metric":true}
```

The model can first search with recipes and then retrieve a result with
recipe (using its exact ID). Try "Find a chicken and rice recipe for eight
people with metric quantities." The AI provider chooses whether to invoke
the tools, and ordinary AI conversations still consume provider quota.
Recipe contents returned by automatic tool calls are sent to the configured
AI provider; put only approved, non-sensitive data in the library.
The module does not execute recipe text or read client-selected files.

## Implementation and testing

- recipes.h: request/library structures and limits
- recipes.c: commands, arguments, plugin lifecycle and tool schemas
- recipes_library.c: bounded file and JSON validation
- recipes_query.c: query matching, scaling and metric conversion
- recipes_builtin.c: immutable original starter recipes
- recipes.example.json: editable sample custom library

The shared library state is immutable after initialization; all per-call
data is local to the current session worker. No additional threads or
mutexes are needed. A per-thread C numeric locale gives consistent decimal
output. Shutdown frees custom library memory after session workers join.

`make test-recipes` tests the actual compiled ABI, stored recipes,
custom-library snapshot and validation, permission checks, output and
search bounds, invalid arguments, scaling, concurrent requests, and real
UDP dispatch with a loopback Gemini fixture (sequential search/detail).
`make WITH_PLUGINS=0 test-recipes` runs direct ABI tests without the daemon.
