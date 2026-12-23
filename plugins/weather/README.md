# AID weather plugin 0.2.0

A native, optional C module for ABI 1. It uses Open-Meteo's geocoding and
forecast APIs directly, independent of the configured AID AI provider. It
does not use Gemini tokens or require a separate weather API key for
non-commercial use of the free hosted service.

## Build and install

On the development VM, from the AID repository root:

```sh
make plugin-weather
make test-weather
sudo systemctl stop aid
sudo make PREFIX=/usr install-weather-plugin
sudo systemctl start aid
```

Use the PREFIX/PLUGIN_DIR appropriate for your existing installation. This
builds and installs only weather.so; version 0.2.0 requires the dev3 daemon
or newer because it uses the new structured-input flag. Upgrade the daemon
together with the module using README-PLUGINS.md. Both
plugins and the daemon use libcurl and json-c (0.13.1 and newer; the parser selects the legacy offset API
automatically with older headers). No additional core packages are introduced.

The global section of /etc/aid/aid.conf, before the first listener block, must
already contain:

```ini
plugins_enabled=true
plugin_directory=/usr/lib/aid/plugins
```

The directory and module need trusted ownership and permissions. Always stop
the daemon before replacing or removing a native .so; restart to rescan. The
ordinary make install does not install weather.so. To remove it, stop the
daemon, remove just weather.so from the configured plugin directory, and start
again. Privileged /plugins disable weather and /plugins enable weather control
new calls without restarting, but do not unload the module or cancel existing
requests.

## Usage

No privileged mode is required.

```text
/weather
/weather --help
/weather Weston, WV
/weather Weston, West Virginia
/weather 26452
/weather --country CA St. John's
/weather --metric --days 5 London, United Kingdom
/weather --days 7 39.04,-80.47
```

Options go before the location. Defaults are Fahrenheit, mph and three days
(including today). Use --metric for Celsius and km/h or --imperial to return
to Fahrenheit and mph; --days accepts 1-7. --country accepts a two-letter
ISO country code. Five-digit postal codes default to US unless a country is
explicitly specified; leading zeroes are preserved.

For city, region requests the geocoder searches the city name and filters
returned candidates by region/country. US state abbreviations are supported;
for ambiguous international names, use --country or coordinates. If multiple
places match, AID lists up to five candidates with coordinates instead of
silently choosing a city. The first matching postal-code result is used and
its resolved location is always displayed. Not every postal code or city is
available in the upstream database.

The response contains model-estimated current conditions (not a live
observation), local date/time, temperature, apparent temperature, humidity,
wind speed/direction/gusts, daily high/low and maximum daily precipitation
probability. Missing numeric fields are shown as N/A. Conditions are decoded
from WMO weather codes. Attribution is included in each forecast.

## Architecture and resource limits

- weather.c: ABI descriptor, command parsing, private settings, output helper.
- weather_http.c: TLS HTTP requests, bounded response buffer, JSON parsing.
- weather_data.c: location resolution, forecast request and output formatting.
- weather.h: private per-call WeatherContext and immutable startup settings.

Each invocation owns its temporary context and HTTP handle. No global
mutable forecast cache, background thread, or new daemon dependency.
The plugin runs on the existing bounded AID session worker budget.
Each of the at most two HTTPS calls has a 4-second connection timeout and
10-second total timeout. Size is limited to 128 KiB per response, including
decompressed bytes; final text uses the ABI's 8 KiB caller-owned buffer.
There are no automatic retries or redirect following. HTTP failures, rate
limits, malformed data and invalid locations are reported to the client.

For additional troubleshooting, set AID_WEATHER_DEBUG=1 in the daemon
environment before startup (in a systemd service drop-in if desired).
The plugin writes a concise [WEATHER] line to stderr with session ID, stage,
curl result, HTTP status, byte count and elapsed time. It does not log
location names, full URLs, or raw upstream responses. This is module-local
debugging; ABI 1 does not yet have a daemon logging callback.

The location name or coordinates are sent to Open-Meteo to fulfill a request.
AID does not send provider credentials or chat history to this service.
The production module has fixed HTTPS endpoints and normal certificate
verification. The loopback endpoint override exists only in a separately
compiled test fixture and is absent from the installable binary.

For automatic invocation from normal Gemini prompts, also set
`ai_tools_enabled=true` in the global daemon config and restart. The weather
operation accepts structured JSON input (location, optional country, days
and metric) as well as its original command-line syntax. AID validates the
arguments, invokes the module and returns its result to Gemini to formulate
a natural-language reply. For example: "What is the forecast for Weston,
West Virginia tomorrow?" Manual /weather commands do not use AI quota;
automatic calls require additional provider requests. See README-PLUGINS.md
for security boundaries and call limits. Weather 0.2.0 is tested against
mock Gemini and Open-Meteo endpoints; live Gemini calls remain unverified.

## Testing

```sh
make test-weather
make test-ai-tools
```

The regression suite uses Python 3's standard library and an in-process
loopback HTTP fixture. It exercises the actual shared library's ABI,
bad input, geocoding, ambiguous locations, ZIP leading zeroes, units, day
limits, forecast formatting, missing fields, malformed JSON, HTTP 429,
oversized response, bounded timeout, short output buffers, and concurrent
callbacks. With plugin support compiled in, it also starts the real daemon
against the mock API and checks /help, /plugins, and UDP command dispatch.
No provider API key or external weather request is needed.

Version 0.1.1 was built with warnings treated as errors against upstream
0.13.1 and 0.16 headers. Both parser branches passed the mock weather suite
against the installed 0.16 runtime. The older runtime itself remains to be
verified on the target system. Normal builds use system development headers.
The real Open-Meteo HTTPS endpoint has not been exercised by the automated test.

## Data sources and terms

- [Open-Meteo Forecast API](https://open-meteo.com/en/docs)
- [Open-Meteo Geocoding API](https://open-meteo.com/en/docs/geocoding-api)
- [Open-Meteo Terms of Use](https://open-meteo.com/en/terms)
- [GeoNames](https://www.geonames.org/)
- [Creative Commons Attribution 4.0](https://creativecommons.org/licenses/by/4.0/)

The plugin formats source data into text and attributes it. Free hosted API
access is subject to Open-Meteo's non-commercial terms and rate limits;
check those terms before distributing or operating a commercial service.
