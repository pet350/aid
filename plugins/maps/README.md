# AID maps plugin 0.1.0

Optional native ABI 1 route planner using the hosted HeiGIT Photon geocoder
and OpenRouteService routing API. No changes to AID's core, listeners, LDAP
authentication, client or plugin SDK are required. Each call runs on the
current session worker, with immutable plugin settings and request-local data.

## Setup

Create a Standard API key at https://account.heigit.org/ (the service offers
a free quota; check the current limits and terms in your account).
The old api.openrouteservice.org hostname was retired in November 2026.
HeiGIT deprecated Pelias on December 18, 2026, so this module uses its
replacement Photon, rather than the legacy geocoder.
The plugin uses:

- `https://api.heigit.org/photon/v1/api`
- `https://api.heigit.org/openrouteservice/v2/directions/<profile>/json`

Both receive the key in the Authorization header. Requests are HTTPS only,
with verified TLS and redirects disabled. Only place queries and coordinates
are sent, never the AID conversation, LDAP credentials or AI key. Use public
places and non-personal coordinates; do not submit private or identifying
location data to the hosted service. Review the provider's terms and privacy
policy. The plugin cannot determine whether an arbitrary place is personal.

Build using the same libcurl and json-c development packages as weather:

```sh
make plugin-maps
make -j"$(nproc)" PREFIX=/usr PYTHON=python3.11 test-maps
sudo make PREFIX=/usr install-maps-plugin
```

Use the same PREFIX/PLUGIN_DIR as your daemon installation. Ordinary
`make install` does not install maps.so. The plugin can also be copied into
the configured, administrator-owned plugin directory manually.

For systemd, store the dedicated key in an administrator-only environment
file rather than putting it on a command line or in the repository:

```sh
sudo sh -c 'test -e /etc/aid/maps.env || install -m 600 /dev/null /etc/aid/maps.env'
sudo chmod 600 /etc/aid/maps.env
sudoedit /etc/aid/maps.env
```

In the file, set `AID_MAPS_API_KEY=YOUR_HEIGIT_KEY` (replace the placeholder).
Optional: `AID_MAPS_DEBUG=1` prints HTTP status, duration and byte counts
without keys, query strings, place names or response bodies. The guarded creation command preserves an existing file.

Add an environment-file directive through `sudo systemctl edit aid`:

```ini
[Service]
EnvironmentFile=/etc/aid/maps.env
```

Then use `sudo systemctl daemon-reload` and `sudo systemctl restart aid`.
Config options `plugins_enabled=true`, `plugin_directory=/usr/lib/aid/plugins`,
and (for AI integration) `ai_tools_enabled=true` are the same as weather.
If the key is absent, the module still loads and /maps --help works;
a route request returns a configuration error. Changes to the key require
a restart.

## Commands

```text
/maps --help
/maps Weston, WV to Rosendale, NY
/maps --metric Clarksburg, WV to Pittsburgh, PA
/maps --walk 39.04,-80.47 to 39.05,-80.46
/maps --bike --metric 39.04,-80.47 to 39.10,-80.45
```

Use a single literal " to " separator, with city/state/country qualifiers
as necessary (or structured JSON when a place itself contains " to ").
Coordinates are latitude,longitude at the input, translated to the routing
API's longitude,latitude order. Default mode is driving and default units
are miles. Other modes are walking and cycling. With ambiguous geocoding,
the module returns candidates (up to three) instead of silently selecting
a similarly named result (unless exactly one candidate matches the input label); the user can refine the query or enter coordinates.
Successful output includes both resolved labels, distance, estimated
duration, and at most 12 instruction steps as a route overview, with
an explicit omission notice when more steps exist. This is not a substitute
for full turn-by-turn navigation, live traffic, closures, or current road
conditions.

The AI can call the same operation automatically:

```text
AID> How far is it to drive from Weston, WV to Rosendale, NY?
AID> How long would it take to cycle from Clarksburg, WV to Bridgeport, WV?
```

The tool receives JSON with required strings origin and destination,
optional mode (drive/walk/bike), and optional boolean metric.
The existing runtime /plugins disable maps command stops new calls.

## Limits and design

- A maximum of two geocoding requests and one routing request per invocation.
- 4-second connection timeout and 10-second total timeout per HTTP request.
- Response buffer bounded to 512 KiB, strict JSON parse, input/output bounds.
- No shell execution, dynamic tool URLs, provider redirects or core changes.
- Not a map renderer, live traffic provider, multi-stop planner, or cached
  geocoding service. Upstream rate/usage limits apply; errors are reported
  without exposing response bodies or API credentials.
- Data: openrouteservice by HeiGIT, OpenStreetMap contributors and associated
  geocoder data sources. Routing API results are CC BY-SA 4.0. See
  https://www.openstreetmap.org/copyright and
  https://creativecommons.org/licenses/by-sa/4.0/.

Tests use localhost fixtures for geocoding, route requests and Gemini
function calling, plus concurrent ABI calls. No API account, quota or network
access is needed. The production module does not contain the test endpoint
override. A real API key and live checks on Jakku are the release validation
step.
