# Recipes plugin (0.3.0)

Optional native AID ABI 1 module. Search a local recipe library, retrieve a recipe
by ID, scale ingredient quantities by serving count, and optionally convert
US volume and mass to metric. Optional online discovery searches TheMealDB's
official API and the English Wikibooks Cookbook. All four operations are
available as manual commands and automatic AI tools. Offline mode is the
default and needs no API key or network lookup. The module uses libc and
the daemon's existing json-c, libcurl and pthread dependencies.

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
never contact the AI provider. The plugin works at the normal AID> prompt.

## Commands

```text
AID> /recipes --help
AID> /recipes
AID> /recipes chicken rice
AID> /recipes breakfast
AID> /recipes search breakfast
AID> /recipes sources
AID> /recipes status
AID> /recipes online --help
AID> /recipes online chicken with rice
AID> /recipes show 2
AID> /recipes bookmarks
AID> /recipes beans paprika
AID> /recipe --help
AID> /recipe chicken-rice-skillet
AID> /recipe chicken-rice-skillet --servings 8
AID> /recipe lemon-garlic-pasta --servings 6 --metric
AID> /recipes scale lemon-garlic-pasta 6 --metric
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

## Optional online search

Online discovery is disabled until the administrator opts in. It does not
change the local library. Use a systemd drop-in (merge this with any existing
drop-ins, preserving their other settings):

```sh
sudo systemctl edit aid
```

```ini
[Service]
Environment=AID_RECIPES_ONLINE=true
Environment=AID_RECIPES_MEALDB_KEY=1
```

TheMealDB key 1 is the provider's development/education test key; use it only
for development and testing. See the [official API guide](https://www.themealdb.com/api.php)
and [terms of use](https://www.themealdb.com/terms_of_use.php) for obtaining a
production key and permitted use. To use Wikibooks alone, omit the MealDB key.
Keep real API keys private (for example, in a root-owned 0600 EnvironmentFile,
not checked into Git). Wikibooks does not require a key.

```sh
sudo systemctl daemon-reload
sudo systemctl restart aid
```

| Environment variable | Default | Purpose |
|---|---|---|
| AID_RECIPES_ONLINE | false | Enable online outbound searches |
| AID_RECIPES_WIKIBOOKS | true | Include Wikibooks when online is enabled |
| AID_RECIPES_MEALDB_KEY | unset | Enable TheMealDB with a valid development or production key |
| AID_RECIPES_DEBUG | false | Log source, status, response size and elapsed time; not keys or queries |
| AID_RECIPES_BOOKMARK_FILE | unset | Enable shared, persistent online bookmarks at an absolute path |

Changes take effect after restart. Invalid boolean values disable the
corresponding feature. Invalid MealDB keys disable that source only; the
offline library remains available. The key is restricted to 128 ASCII
letters, digits, underscores or hyphens. Source status never prints it.

```text
AID> /recipes sources
AID> /recipes online beef stew
AID> /recipes online --source wikibooks lasagna
AID> /recipes online --source mealdb chicken
AID> /recipeweb --source all apple pie
```

The reserved /recipes words online, sources, status, show, bookmark,
bookmarks and unbookmark select online/bookmark functions; scale selects local scaling. Prefix a local search with "search "
when needed.
TheMealDB uses V1 name search (not a general ingredient filter), and
Wikibooks uses [MediaWiki search](https://www.mediawiki.org/wiki/API:Search)
restricted to the English Cookbook namespace. Wikibooks matches may include
cooking reference pages, not only individual recipes. Results list at most
five numbered titles and direct source links per enabled provider (ten total). Non-ASCII
characters in returned titles are displayed as question marks in this
ASCII-oriented release; local searches and inputs stay unchanged.

Select a numbered result with `/recipes show 2` (or `/recipeshow 2`).
Numbers refer to the latest online search in the current AID session,
are cleared by a new valid search (even if it fails) and expire after 30 minutes. There
are at most 64 cached sessions; older results may be evicted. TheMealDB
detail includes the original ingredient amounts and preparation text when
available. Wikibooks detail displays a bounded plaintext extract when
available, falling back to source markup or a link. Long results are
truncated with a source reference. Remote recipe data is untrusted.
No serving-size scaling or metric conversion is attempted for online
recipes; original servings/units may not be available. Local `/recipe`
still supports scaling. No commercial cooking websites are scraped.

## Persistent recipe bookmarks

Numbered results are temporary; each saved online recipe has a stable UUIDv4.
Enable bookmark storage once on the daemon host:

```sh
sudo install -d -m 0700 /var/lib/aid/recipes
sudo systemctl edit aid
```

Add the environment setting to the existing [Service] section (retain
your online-source settings):

```ini
[Service]
Environment=AID_RECIPES_BOOKMARK_FILE=/var/lib/aid/recipes/bookmarks.json
```

The directory and bookmark file must be owned by the daemon's effective
user, and the directory must not be group/world-writable. For a non-root
service, assign the private directory to that service account. The plugin
creates the file on first save with mode 0600; no need to create it
manually. Restart the daemon. The path is not an aid.conf setting.

```text
AID> /recipes online chicken with rice
AID> /recipes show 2
AID> /enable
AID# /recipes bookmark 2
AID# /recipes bookmarks
AID# /recipes bookmarks 2
AID# /recipes show 01234567-89ab-4def-8123-456789abcdef
AID# /recipes unbookmark 01234567-89ab-4def-8123-456789abcdef
```

Use the UUID actually returned by bookmark, rather than the example above.
The list uses 20 entries per page. Up to 64 bookmarks are supported; saving
the same source and source ID again returns its existing UUID. All sessions
can list and retrieve the shared bookmarks; only privileged manual requests
can add or remove them. AID does not yet associate persistent bookmarks
with individual authenticated users. The file stores title, provider ID,
source and UUID, not a full offline copy of ingredients or instructions.
UUIDs remain stable across restarts and new searches. If the source is
disabled or unavailable, use the stored reference to locate the recipe.
A malformed or untrusted file disables bookmark storage without disabling
other recipe operations. Updates are atomic, with a private temporary file
and fsync. Do not share the same file between multiple daemon processes.

Only the supplied search keywords are sent to the selected sources; do not
include private information. Automatic calls can send the search results
to the configured AI provider. Online results are untrusted data; no
external result URL is followed. HTTPS certificate verification is required.
Each search provider uses at most one request; Wikibooks detail can make a
second request for source markup if no extract is available. Each request has
a four-second connect timeout, ten-second total timeout, 256 KiB response
cap and no redirects or retries.
Partial failures are reported without discarding successful results.
The source URL attributes each result to TheMealDB or Wikibooks contributors
([Wikibooks Cookbook](https://en.wikibooks.org/wiki/Cookbook:Table_of_Contents),
whose text is available under CC BY-SA). TheMealDB terms prohibit scraping
its website; this module only calls its official API.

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

The automatic tool schemas describe four calls:

```json
{"query":"chicken rice"}
```

```json
{"id":"chicken-rice-skillet","servings":8,"metric":true}
```

```json
{"query":"beef stew","source":"all"}
```

```json
{"selection":"2"}
```

The recipeweb tool performs online discovery (the source field is optional).
The recipeshow tool can retrieve a current search result number or saved UUID.
AI tools are read-only; bookmark changes must be made by a privileged client.
It returns a clear disabled message if online search is not configured.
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
- recipes_websearch.c: online settings, source registry, result formatting
- recipes_http.c: bounded HTTPS transfers and diagnostics
- recipes_mealdb.c: TheMealDB name search and detail
- recipes_wikibooks.c: Wikibooks Cookbook search and detail
- recipes_detail_online.c: bounded, terminal-safe online detail
- recipes_state.c: session result lists and persistent UUID bookmarks
- recipes.example.json: editable sample custom library

The offline recipe library and online source settings are immutable after
initialization. Session results and shared bookmarks reside in a bounded
plugin state substructure protected by one mutex. Network calls run outside
the mutex, on the current session worker, and no additional threads are created. A per-thread C numeric locale gives consistent decimal
output. Shutdown frees custom library memory after session workers join.

`make test-recipes` tests the actual compiled ABI, stored recipes,
custom-library snapshot and validation, permission checks, output and
search bounds, invalid arguments, scaling, concurrent requests, and real
UDP dispatch with a loopback Gemini fixture (sequential search/detail).
The online tests additionally mock both recipe APIs, exercise configuration,
request encoding, source selection, limits, malformed data, redirects, timeouts,
partial failures, concurrent requests, numbered selection, session isolation,
UUID persistence and deduplication, privilege checks, automatic Gemini calls. The fixture's
loopback override is compiled only into the test module; normal recipes.so
does not honor AID_RECIPES_TEST_PORT. No live API or production credentials
are needed by the tests.
`make WITH_PLUGINS=0 test-recipes` runs direct ABI tests without the daemon.
