# Onboarding Flow — Implementation Spec

This document specifies the complete device onboarding experience, step by step,
from first power-on to displaying a calendar. It is the single source of truth
for implementing and testing the flow.

---

## Two Onboarding Paths

### Path A: DIY Builder

User finds the GitHub repo, orders hardware, assembles and flashes the ESP32
themselves. They need:

1. **Hardware guidance** in README — exact parts list with links, wiring diagram,
   soldering notes, case options.
2. **Firmware flashing** — PlatformIO instructions, `pio run -t upload`.
3. **HA integration install** — HACS one-click or manual copy.
4. Then they follow the standard onboarding flow below (Step 1 onwards).

**README must cover**: BOM, wiring, flashing, HA integration install. The firmware
handles everything from first boot.

### Path B: Pre-built Device (bought from you)

User receives a fully assembled device with firmware pre-flashed. When they open the box
and plug it in:

1. Display immediately shows the setup screen with QR codes.
2. They scan a QR to connect their phone to the device's WiFi AP.
3. They enter their home WiFi credentials (and optionally HA URL).
4. The device finds HA, announces itself, and appears in the HA UI.

**The out-of-box experience is 100% guided by the display and captive portal.**
No terminal, no documentation needed. The only prerequisite is that they already
have Home Assistant running with the integration installed.

For Path B, include a **printed card in the box** with:
- "1. Plug in the display"
- "2. Scan the QR code on the screen with your phone"
- "3. Enter your WiFi password"
- "4. Open Home Assistant → Settings → Devices — your calendar will appear"
- "Prerequisite: Install the E-Ink Calendar integration from HACS first"
- QR code linking to the HACS install page / GitHub repo

### What both paths share

Everything from Step 1 onwards is identical. The only difference is how the user
gets to the point of having a powered-on, firmware-loaded ESP32.

---

## Actors

| Actor | Description |
|-------|-------------|
| **ESP32** | E-Ink Calendar device (firmware) |
| **HA** | Home Assistant instance with `eink_calendar` custom component loaded |
| **User** | Person with physical access to the ESP32 and a browser open to HA |

---

## Prerequisites

- HA has the `eink_calendar` integration installed (HACS or manual copy).
- The integration is **not** yet configured (no config entries exist).
- ESP32 is flashed with firmware v1.0.0+.
- ESP32 and HA are on the same LAN (or will be after WiFi setup).

---

## Step 1: First Boot — WiFi Provisioning

**Actor**: ESP32

1. ESP32 powers on. No WiFi credentials in NVS → enters setup mode.
2. Starts WiFiManager AP: SSID `EinkCal-Setup`, IP `192.168.4.1`.
3. Display shows pre-rendered setup screen with:
   - QR code for WiFi network (`WIFI:T:nopass;S:EinkCal-Setup;;`)
   - QR code for config URL (`http://192.168.4.1`)
   - Text: "Scan to connect"
4. User connects phone/laptop to `EinkCal-Setup` WiFi.
5. Captive portal opens (or user navigates to `http://192.168.4.1`).
6. WiFiManager shows a form:
   - **WiFi SSID** (scanned list)
   - **WiFi Password**
   - **HA URL Override** (optional — leave blank for mDNS discovery)
   - **Refresh Interval** (minutes, default 15)
7. User fills in WiFi credentials, clicks Save.
8. `saveParamsCallback()` fires:
   - Stores HA URL override (if given) in `config.ha_url`
   - Stores refresh interval in `config.refresh_interval`
   - Sets `config.configured = true`, `config.discovered = false`
   - Saves to NVS, clears ETag cache
9. WiFiManager connects to the home WiFi network.

**Success**: ESP32 is on the home WiFi. Proceed to Step 2.
**Failure**: the portal times out (10 min) with no connection → the setup screen stays on the display → deep sleep 5 min → retry from Step 1.

If saved credentials later stop working, the device does **not** reopen the portal on
every boot. The failure follows the firmware error policy (see "Error policy" in
`CLAUDE.md`): silent at first, with the calendar left up and a retry in 60s; at the 5th
consecutive failure (the 1st if HA has never accepted the device) the `wifi_failed`
error screen is drawn once and the `EinkCal-Setup` network is opened for 10 minutes;
retries back off to 5 then 15 minutes.

### Re-entering setup mode

Power on, then press BOOT (GPIO0) within 3 seconds and hold it for 2 seconds (holding it *while* applying power enters download mode instead). This forces the config portal
even when WiFi credentials are already saved. The stored ETag is cleared, so the
calendar is redrawn over the setup screen at the next successful check-in.

---

## Step 2: Discover and Announce to Home Assistant

**Actor**: ESP32 → HA

Discovery and announce are a single step. The ESP32 finds all HA instances on the
network and tries announcing to each one until one accepts.

### If `config.ha_url` is already set (override or previous discovery)

Announce directly to that URL. Skip mDNS.

### If no URL is set (first boot, no override)

1. Start mDNS responder: `MDNS.begin("eink-cal-XXXX")` (last 5 chars of MAC).
2. Query `_home-assistant._tcp` service.
3. For each discovered instance, POST to `/api/eink_calendar/announce`:
   ```json
   {
     "mac": "AA:BB:CC:DD:EE:FF",
     "name": "EinkCal-EE:FF",
     "firmware_version": "1.0.0"
   }
   ```
4. Stop on first instance that returns `configured` or `pending`.

### Announce response handling (per instance)

HA `EinkCalendarAnnounceView.post()` processes the request:

a. **MAC already has a config entry** → return `configured` (jump to Step 4).
   ESP32 saves this URL as `config.ha_url`, stores endpoints.

b. **MAC has a pending discovery flow** → return `{"status": "pending"}`.
   ESP32 saves this URL, stops trying other instances.

c. **First announce for this MAC** →
   - Fires `config_entries.flow.async_init(DOMAIN, context={"source": "discovery"})`
   - "Discovered: E-Ink Calendar" card appears in **Settings → Devices & Services**
   - Returns `{"status": "pending"}`
   - ESP32 saves this URL, stops trying other instances.

d. **404** → integration not installed on this HA instance. ESP32 saves the URL
   (HA is there, just not ready) and shows the `not_installed` error screen.
   Retries follow the firmware error policy (60s, backing off to 5 then 15 min —
   see "Error policy" in `CLAUDE.md`).

e. **Other HTTP error** (connection refused, timeout, 5xx) → try next mDNS result.

### When pending

- Display shows the `awaiting_setup` error screen (drawn once, at the first poll)
- Deep sleep 60 seconds for the first 30 polls, then the error policy's back-off
  (5 min, then 15 min)
- On wake, announces to the saved URL directly (no mDNS re-discovery needed)

### When no instances found or all fail

- ESP32 does **not** sleep — it stays on WiFi and starts a web server on its DHCP IP
- Display shows a **runtime-generated QR code** pointing to `http://<current_ip>`
  plus instructions: "HOME ASSISTANT NOT FOUND — Scan the QR code to enter the Home
  Assistant address" (in the firmware's build language)
- User scans QR → opens a simple form in their browser → enters HA URL → submits
- ESP32 saves the URL and immediately retries `discoverAndAnnounce()`
- If no submission within 10 minutes → sleep, with the QR screen left up. The screen
  and form are shown **once**: later boots keep looking for HA via mDNS quietly,
  following the error policy's retry delays (60s, backing off to 5 then 15 min)

This is a distinct state from "no WiFi" (which shows the WiFiManager AP setup screen).
The QR code URL depends on the DHCP-assigned IP, so it must be generated at runtime
using the `ricmoo/QRCode` library rendered directly onto the e-ink display.

### Edge cases

- **Multiple HA instances**: ESP32 tries each one. The first instance that has the
  `eink_calendar` integration loaded will accept the announce. Others return HTTP
  errors (404 — no announce endpoint) and are skipped.
- **HA behind reverse proxy / non-standard port**: User must use the URL override field.
- **mDNS not working**: Some routers block mDNS. The URL override is the fallback.

### Security note

The announce endpoint is unauthenticated. Any device on the LAN can trigger a
discovery flow. This is acceptable because:
- The user must explicitly click "Configure" in HA to complete setup
- MAC-based auth is enforced on all subsequent bitmap requests
- This matches how other HA integrations work (e.g., Chromecast, ESPHome discovery)

---

## Step 3: User Configures Device in Home Assistant

**Actor**: User (in HA UI)

1. User sees notification or goes to **Settings → Devices & Services**.
2. The "Discovered" section shows: **E-Ink Calendar** — "EinkCal-EE:FF".
3. User clicks **Configure**.
4. HA shows the `configure` step form:

   | Field | Type | Default | Required |
   |-------|------|---------|----------|
   | Device Name | text | "EinkCal-EE:FF" (from ESP32) | yes |
   | Calendars | entity selector (calendar, multi) | [] | no |
   | Waste Calendars | entity selector (calendar, multi) | [] | no |
   | Layout | dropdown (Landscape/Portrait) | Landscape | no |
   | Show Legend | boolean | true | no |
   | Weather Entity | entity selector (weather) | — | no |
   | Refresh Interval | number (1–1440 min) | 15 | no |

5. User selects at least one calendar, optionally picks weather entity, clicks Submit.
6. `async_step_configure()` creates the config entry:
   - `data`: `{device_name, mac_address, firmware_version}`
   - `options`: `{calendars, waste_calendars, layout, show_legend, weather_entity, refresh_interval}`
7. `async_setup_entry()` runs:
   - Creates device in device registry (identifier = MAC)
   - Sets up coordinator (fetches calendar + weather data)
   - Registers camera, image, sensor platforms
   - HTTP views are already registered (from `async_setup`)

**Result**: Config entry exists. Next ESP32 announce will get `configured` response.

### Implementation gap — confirmation step

Currently `async_step_discovery` goes straight to the configure form. HA convention
is to show a short confirmation step first ("E-Ink Calendar device found. Set up?")
before showing the full form. This should be added:

```python
async def async_step_discovery(self, discovery_info):
    mac = discovery_info["mac"]
    await self.async_set_unique_id(mac)
    self._abort_if_unique_id_configured()
    self._discovery_info = discovery_info
    self.context["title_placeholders"] = {"name": name}
    # Show confirmation before full config
    return await self.async_step_confirm()

async def async_step_confirm(self, user_input=None):
    if user_input is not None:
        return await self.async_step_configure()
    return self.async_show_form(
        step_id="confirm",
        description_placeholders={"name": self._discovery_info["name"]},
    )
```

Needs matching `strings.json` entry for the confirm step description.

---

## Step 4: ESP32 Receives Configuration

**Actor**: ESP32 → HA

1. ESP32 wakes from deep sleep, reconnects WiFi, announces again.
2. HA finds existing config entry for this MAC → returns:
   ```json
   {
     "status": "configured",
     "entry_id": "abc123...",
     "refresh_interval": 15,
     "endpoints": {
       "black_top": "/api/eink_calendar/bitmap/abc123.../black_top",
       "black_bottom": "/api/eink_calendar/bitmap/abc123.../black_bottom",
       "red_top": "/api/eink_calendar/bitmap/abc123.../red_top",
       "red_bottom": "/api/eink_calendar/bitmap/abc123.../red_bottom",
       "check": "/api/eink_calendar/bitmap/abc123.../check"
     },
     "firmware_update": {
       "version": "1.1.0",
       "url": "/api/eink_calendar/firmware/abc123...",
       "size": 1234567
     }
   }
   ```
   The `firmware_update` field is **optional** — it is only included when a newer
   firmware has been uploaded via the `upload_firmware` service and the device's
   reported `firmware_version` differs from the stored version.
3. ESP32 `announceAndConfigure()` processes:
   - Stores `entry_id` in `config.entry_id`
   - Converts `refresh_interval` to seconds → `config.refresh_interval`
   - Sets `config.discovered = true`
   - Saves config and endpoints to NVS

**Result**: ESP32 knows its endpoints. Proceed to Step 5.

---

## Step 5: Fetch and Display Calendar

**Actor**: ESP32 → HA

1. **ETag check**: GET `{ha_url}{endpoints.check}` with headers:
   - `If-None-Match: {cached_etag}`
   - `X-MAC: AA:BB:CC:DD:EE:FF`
   - `X-Firmware-Version: {firmware_version}` (used by HA to update the firmware version sensor)

2. HA `EinkCalendarBitmapView.get()` processes:
   - Validates entry_id exists and belongs to `eink_calendar` domain
   - Validates `X-MAC` header matches the config entry's MAC
   - Updates firmware version from `X-Firmware-Version` header (if present)
   - Computes ETag from coordinator data timestamp
   - If ETag matches and no force refresh pending → return **304 Not Modified**

3. **If 304**: ESP32 skips display refresh, updates `last_check_epoch`, deep sleeps.

4. **If 200** (or no cached ETag): Download all 4 bitmap layers sequentially:
   - GET `{ha_url}{endpoints.black_top}` with `X-MAC` header
   - GET `{ha_url}{endpoints.black_bottom}` with `X-MAC` header
   - GET `{ha_url}{endpoints.red_top}` with `X-MAC` header
   - GET `{ha_url}{endpoints.red_bottom}` with `X-MAC` header

5. For each layer:
   - HA renders the calendar on-demand from coordinator data
   - Returns binary bitmap (~80KB per chunk) with ETag header
   - ESP32 stages chunk to LittleFS

6. ESP32 initializes display, reads chunks from LittleFS to display memory via SPI.
7. ESP32 triggers display refresh (~37 seconds for tri-color).
8. Saves new ETag to cache.
9. Disconnects WiFi, enters deep sleep for `refresh_interval` seconds.

### Rendering on HA side

When a bitmap request arrives:
1. Get coordinator from `hass.data[DOMAIN][entry_id]`
2. Coordinator has cached data: `{calendar_events, waste_events, weather_data, timestamp}`
3. Call `render_calendar(events, waste, weather, timestamp, options)` in executor
4. `RenderedCalendar` object provides `get_black_top()`, etc. → raw bytes

### Performance consideration

Currently, each layer request triggers a full render. The coordinator should cache
the rendered result and only re-render when the data changes. This is a v1.1 optimization.

---

## Steady State (subsequent boots)

After initial onboarding, the flow simplifies:

```
Boot → WiFi connect
  → Announce (gets "configured" + endpoints + optional OTA info)
  → OTA available? → download & flash → reboot
  → ETag check
    → 304: sleep
    → 200: download 4 chunks → display → sleep
```

The announce call on every boot ensures:
- ESP32 always has fresh endpoints (in case HA restarts and entry_id changes)
- HA knows the device is still alive (for device status tracking)
- OTA firmware updates are applied promptly

---

## Error Recovery Matrix

| Situation | ESP32 behavior | Recovery |
|-----------|---------------|----------|
| WiFi connect fails | Silent at first (calendar stays), retry in 60s; at the 5th consecutive failure (1st during setup) the `wifi_failed` error screen is drawn once and the `EinkCal-Setup` network opens for 10 min; retries back off to 5 then 15 min | Fix the network, or join the setup network to change WiFi settings; hold BOOT to reconfigure at any time |
| Setup portal times out (first-time setup or BOOT held) | Setup screen stays → sleep 5 min | Next boot starts over: the portal again if no WiFi is saved, otherwise a normal connect |
| mDNS finds nothing (first-time setup) | Show QR code to web form on device IP, once; later boots retry mDNS quietly, backing off | User enters HA URL manually |
| Announce 404 (no integration) | `not_installed` error screen → retry per error policy (60s, backing off) | User installs integration; ESP32 polls |
| Announce other HTTP error | Error screen with "Code:" line → retry per error policy | Retry |
| Announce returns `pending` | `awaiting_setup` error screen → sleep 60s (30 polls, then back-off) | User must configure in HA |
| Bitmap 403 (MAC mismatch) | Log error → sleep | Device may need re-onboarding |
| Bitmap 503 (no data yet) | Retry after sleep | Coordinator is still fetching data |
| Bitmap 500 (render error) | Show error → sleep | Check HA logs |
| Config entry deleted in HA | Next announce → starts new discovery | User reconfigures |

---

## Reconfiguration Scenarios

### User changes calendars/weather in HA
1. User goes to device Options in HA → changes settings → saves.
2. Coordinator refreshes data, new render produces different bitmap.
3. ETag changes.
4. Next ESP32 check → 200 → downloads new bitmaps.

### User deletes device in HA
1. Config entry removed.
2. Next ESP32 announce → MAC not found → new discovery flow starts.
3. "Discovered" card reappears.

### ESP32 moves to different WiFi
1. Hold BOOT button → enter setup mode.
2. Configure new WiFi.
3. `saveParamsCallback` clears `discovered` flag.
4. Re-announce triggers new discovery (or reconnects if same HA).

### User changes HA URL
1. Hold BOOT button → enter setup mode.
2. Enter new URL in HA URL Override field.
3. `saveParamsCallback` clears `discovered` flag and cache.
4. Re-announce to new HA instance.

---

## Display States (what the user sees on the e-ink screen)

The display is the primary communication channel, especially for Path B (pre-built)
users who have no terminal or logs. Every state the device can be in must show a
clear, helpful message on screen.

| State | Display Content | Notes |
|-------|----------------|-------|
| **Setup mode** | QR code (WiFi AP) + QR code (config URL) + "Scan to connect" | Generated at runtime via `ricmoo/QRCode` |
| **Connecting to WiFi** | "Connecting to WiFi..." | Brief, may not be visible (fast transition) |
| **WiFi failed** | Nothing at first (calendar stays); `wifi_failed` error screen at the 5th consecutive failure (1st during setup): "Could not join the WiFi network <name>" + QR code for the `EinkCal-Setup` network | Drawn once; the setup network is open for 10 minutes after it is drawn |
| **Discovering HA** | "Looking for Home Assistant..." | Only shown if mDNS takes time |
| **HA not found** | Runtime QR code → `http://<device_ip>` + "Scan the QR code to enter the Home Assistant address" | Web form served on current WiFi IP. Shown once during first-time setup; later boots retry quietly |
| **Integration not installed** | `not_installed` error screen | Polls every 60s, backing off per the error policy, until endpoint appears |
| **Waiting for HA config** | `awaiting_setup` error screen: "Integration: WAITING FOR SETUP" + "open Settings > Devices & services and add the discovered E-Ink Calendar" | Critical for Path B — user needs to know what to do next. Drawn at the first poll |
| **Fetching calendar** | "Updating calendar..." | Brief transition state |
| **Calendar displayed** | The actual rendered calendar | Normal operation |
| **Announce error** | Error screen for the classified problem, with a "Code:" line (problem name + HTTP status / TLS code) | Drawn at the first failure during setup, at the 5th consecutive failure afterwards |
| **Render/download error** | Nothing at first (calendar stays); `download_failed` error screen at the 5th consecutive failure | See "Error policy" in `CLAUDE.md` |

### Implementation notes for display messages

- `display_show_setup_screen()` — runtime QR codes via `ricmoo/QRCode`
- `display_show_error_screen()` — every error and waiting state, including a
  WiFi failure, with text built by `error_screen.h` (same layout for every problem:
  failing layer, WiFi / Home Assistant / Integration status rows, cause and
  recovery, "Code:" line). See "Error policy" in `CLAUDE.md`.
- `display_show_error(message)` — no longer called by the firmware
- All messages should be readable at arm's length (large e-ink text)
- Screen text is in the firmware's build-time language: English by default, French
  with `make build FW_LANG=fr` (one language per firmware image; see "Firmware
  language" in `CLAUDE.md`). This covers the setup screens (`ui_text.h`), the error
  screens (`error_screen.h`), the Home Assistant address form and the field labels on
  the WiFi portal's Setup page. Panel text is ASCII-only, so French is unaccented
  there. Screen text quoted in this document is the English build's.
- The error screen title is drawn in black at double size; it gets half the line
  width (35 characters)

### "Waiting for HA config" state

This is the most confusing moment for Path B users. The device is on their WiFi,
has found HA, but the user hasn't configured it yet. The `awaiting_setup` screen
says so and where to go:

```
Problem: E-Ink Calendar integration

WiFi:            OK (<network>, IP <device ip>)
Home Assistant:  OK
Integration:     WAITING FOR SETUP

Home Assistant has found this device but it is not set up yet.
In Home Assistant, open Settings > Devices & services
and add the discovered E-Ink Calendar.
Address: <ha url>
```

The device then polls every 60 s (for 30 polls, then backs off) and draws the
calendar as soon as HA reports it configured.

---

## Future Improvements (not in v1.0.0)

1. **Confirmation step in discovery flow** — show "Device found, set up?" before full config form.
2. **Render caching** — cache rendered bitmap in coordinator, don't re-render per request.
3. **Device status tracking** — record last announce time, show "online/offline" in HA.
4. ~~**Firmware update via HA**~~ — **Implemented in v1.1.0.** The announce response includes `firmware_update` when an update is available, and the ESP32 firmware downloads and flashes it via `http_ota_update()` (streaming 4KB buffer with watchdog management and stall detection). On success, the device reboots into the new firmware.
5. **Runtime QR code on "Waiting" screen** — link to HA integrations page for easy navigation.
6. ~~**Bilingual display messages**~~ — **Implemented as a build-time option** (`make build FW_LANG=fr`, English by default; one language per firmware image). Still open: choosing the language at runtime, in WiFiManager or from the HA config.
