/**
 * E-Ink Calendar
 *
 * Battery-powered IoT calendar display using:
 * - ESP32 microcontroller
 * - Waveshare 12.48" tri-color e-paper display
 * - WiFiManager for easy WiFi setup
 * - Home Assistant native discovery via announce API
 * - Server-rendered calendar bitmap with ETag caching
 */

#include <WiFiManager.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <esp_task_wdt.h>
#include <esp_mac.h>
#include <LittleFS.h>
#include "config.h"
#include "http_client.h"
#include "display.h"
#include "url_validation.h"
#include "diagnostics.h"
#include "error_policy.h"
#include "error_screen.h"
#include "ui_text.h"

// Watchdog timeout in seconds - if the ESP32 hangs longer than this, it reboots
#define WDT_TIMEOUT 120

// Waveshare display version (1 or 2, depending on hardware revision)
int Version = 1;

// Deep sleep duration in microseconds
#define uS_TO_S_FACTOR 1000000ULL

// Setup button GPIO - hold during boot to enter configuration mode
// GPIO0 is the BOOT button on most ESP32 dev boards
#define SETUP_BUTTON_PIN 0
#define BUTTON_HOLD_TIME_MS 2000  // Hold for 2 seconds to enter setup

// Announce polling interval when waiting for HA configuration (ms)
#define ANNOUNCE_POLL_INTERVAL 30000

// Device info — FIRMWARE_VERSION is injected by PlatformIO from firmware.version
#define DEVICE_NAME_PREFIX "EinkCal"

// WiFiManager custom parameters (shown on the advanced "Setup" page)
char ha_url_override[128] = "";
WiFiManagerParameter custom_ha_url("ha_url", ui_text()->web_param_ha_url, "", 128);
char refresh_interval_str[8] = "15";
WiFiManagerParameter custom_refresh_interval("refresh", ui_text()->web_param_refresh, refresh_interval_str, 8);

// Global state
Config config;
CacheState cache;
BitmapEndpoints endpoints;
uint8_t* chunk_buffer = NULL;

// Boot count for debugging
RTC_DATA_ATTR int bootCount = 0;

// OTA crash guard — survives deep sleep but resets on power cycle
RTC_DATA_ATTR int otaFailCount = 0;
#define OTA_MAX_RETRIES 3

// Boot diagnostics — survive deep sleep, reset on power cycle.
// currentStage advances as this boot progresses; on the next boot it becomes
// prevBootStage, which is how we learn where an unexpected reset happened.
RTC_DATA_ATTR uint8_t currentStage = STAGE_BOOT;
RTC_DATA_ATTR uint8_t prevBootStage = STAGE_BOOT;
RTC_DATA_ATTR uint32_t lastSleepSeconds = 0;

// Sleep duration HA commanded on the last check-in, in seconds. Lives in RTC
// memory (survives deep sleep, costs no flash) rather than NVS: HA now varies
// this per cycle for quiet hours, and persisting every change would burn the
// flash — a value that moves each wake is ~35k writes/year against a ~100k
// cycle budget. config.refresh_interval stays the NVS baseline, used when
// nothing has been commanded (power-on reset clears RTC memory to 0).
RTC_DATA_ATTR uint32_t commandedSleepSeconds = 0;

// An error that occurred while WiFi was off (during the display refresh), held
// here until the next boot can report it. Empty string means nothing pending.
RTC_DATA_ATTR char pendingError[32] = "";
RTC_DATA_ATTR char pendingErrorDetails[64] = "";

// Failure state for the error policy (see error_policy.h): consecutive failed
// boots and which error screen, if any, is on the panel.
//
// RTC_NOINIT rather than RTC_DATA: the bootloader re-initialises RTC_DATA
// variables on every reset that isn't a deep-sleep wake, so a brownout or
// watchdog reset *during the error-screen refresh* would forget the screen
// was attempted and restart the fast retries — on exactly the tired battery
// that caused it. NOINIT memory is never initialised; error_state_validate()
// checks its magic word in setup() and resets it on power-on.
RTC_NOINIT_ATTR ErrorState errorState;

// Details of this boot's failed request, for the error screen's "Code:" line.
// Not RTC: only meaningful until this boot goes back to sleep.
int failureHttpCode = 0;
RequestFailure failureDetail = {};

// Name of the WiFi setup access point (also shown on error screens)
static const char* const SETUP_AP_NAME = "EinkCal-Setup";

// Diagnostics for this boot, assembled in setup() and sent on every check-in
DeviceDiagnostics diagnostics;

// TCP listener on port 443 — prevents Android 12+ "connection refused" on HTTPS probes
WiFiServer httpsRedirectServer(443);

// Forward declarations
void saveParamsCallback();
bool updateCalendar(Problem* problem);
Problem noteRequestFailure(RequestKind kind, int httpCode, const RequestFailure& failure);
Problem announceTo(const char* ha_url, bool adopt);
bool attemptRecovery(Problem* problem);
bool rediscoverHomeAssistant();
void failBoot(Problem problem, bool settingUp);
bool showErrorScreen(Problem problem, const char* wifiSsid = NULL);
enum FormOutcome { FORM_TIMED_OUT, FORM_SUBMITTED, FORM_HA_ANSWERED };
FormOutcome serveHaUrlForm(unsigned long timeoutMs, bool probeHomeAssistant);
bool homeAssistantAnswers();
void enterDeepSleep(uint32_t seconds);
uint32_t effectiveSleepSeconds(uint32_t commanded, uint32_t fallback);
bool isSetupButtonHeld(bool poweredOn);
Problem discoverAndAnnounce(bool* haFound);
bool promptForHaUrl();
void startHttpsRedirect();
void stopHttpsRedirect();
void handleHttpsRedirectClients();
String getDeviceMac();
String getDeviceName();
void markStage(BootStage stage);
void setPendingError(const char* error, const char* details);
void flushPendingError(const char* mac);

void setup() {
  Serial.begin(115200);
  delay(100);

  // Reconfigure the existing watchdog timer (Arduino framework already inits it)
  esp_task_wdt_config_t wdt_config = {
    .timeout_ms = WDT_TIMEOUT * 1000,
    .idle_core_mask = 0,
    .trigger_panic = true
  };
  esp_task_wdt_reconfigure(&wdt_config);
  esp_task_wdt_add(NULL);

  bootCount++;

  // Roll this boot's diagnostics over from the previous one before we start
  // advancing stages again. A hard brownout can leave RTC memory unreliable
  // even though the reset reason itself stays trustworthy, so bounds-check it.
  prevBootStage = (currentStage <= STAGE_SLEEPING) ? currentStage : STAGE_BOOT;
  currentStage = STAGE_BOOT;

  esp_reset_reason_t resetReason = esp_reset_reason();

  // Error state lives in uninitialised RTC memory (see its declaration)
  error_state_validate(&errorState, resetReason == ESP_RST_POWERON);
  diagnostics.reset_reason = diag_reset_reason_name(resetReason);
  diagnostics.last_stage = diag_stage_name(prevBootStage);
  diagnostics.boot_count = (uint32_t)bootCount;
  diagnostics.last_sleep_s = lastSleepSeconds;
  diagnostics.free_heap = ESP.getFreeHeap();

  Serial.printf("\n\n=== E-Ink Calendar Boot #%d ===\n", bootCount);
  Serial.printf("MAC: %s\n", getDeviceMac().c_str());
  Serial.printf("Reset reason: %s | previous boot reached: %s | slept: %us\n",
                diagnostics.reset_reason, diagnostics.last_stage,
                diagnostics.last_sleep_s);
  if (pendingError[0] != '\0') {
    Serial.printf("Pending error from previous boot: %s (%s)\n",
                  pendingError, pendingErrorDetails);
  }

  // Initialize setup button pin
  pinMode(SETUP_BUTTON_PIN, INPUT_PULLUP);

  // Initialize config system
  config_init();

  // Load saved configuration
  bool hasConfig = config_load(&config);
  cache_load(&cache);
  bool hasEndpoints = endpoints_load(&endpoints);

  // The stored ETag is the fingerprint we'll send as If-None-Match. It only
  // persists after a completed refresh, so a device stuck in a retry loop
  // keeps presenting the same stale fingerprint every boot.
  diagnostics.display_valid = cache.display_valid;
  Serial.printf("Stored fingerprint: %s (display_valid: %s)\n",
                cache.etag[0] != '\0' ? cache.etag : "(none)",
                cache.display_valid ? "yes" : "no");

  Serial.printf("Config loaded: %s\n", hasConfig ? "yes" : "no");
  if (hasConfig || strlen(config.ha_url) > 0) {
    Serial.printf("HA URL: %s\n", config.ha_url);
    Serial.printf("Entry ID: %s\n", config.entry_id);
    Serial.printf("Refresh interval: %d seconds\n", config.refresh_interval);
    Serial.printf("Discovered: %s\n", config.discovered ? "yes" : "no");
  }

  // Check if setup button is held - force config portal
  bool forceSetup = isSetupButtonHeld(resetReason == ESP_RST_POWERON);
  if (forceSetup) {
    Serial.println("Setup button held - forcing configuration mode");
  }

  // Initialize WiFiManager
  WiFiManager wm;

  // Set timeout for config portal (10 minutes for first-time setup)
  wm.setConfigPortalTimeout(600);

  // Portal behavior
  wm.setCaptivePortalEnable(true);
  wm.setConfigPortalBlocking(true);
  wm.setConnectRetries(5);
  wm.setConnectTimeout(10);

  // Clean UI: hide info/update/erase, just show WiFi setup
  wm.setShowInfoUpdate(false);
  wm.setShowInfoErase(false);
  const char* menuItems[] = {"wifi", "param", "exit"};
  wm.setMenu(menuItems, 3);

  // Move advanced params (HA URL, refresh) to a separate "Setup" page
  wm.setParamsPage(true);

  // Start HTTPS redirect server when AP comes up (must wait for AP to be active)
  wm.setAPCallback([](WiFiManager* wm) {
    startHttpsRedirect();
  });

  // Friendly title and styling
  wm.setTitle("E-Ink Calendar");
  wm.setDarkMode(false);
  wm.setCustomHeadElement(
    "<style>"
    "body{font-family:-apple-system,sans-serif}"
    ".msg{padding:12px;background:#e8f5e9;border-radius:8px;margin:10px 0}"
    "h1{font-size:1.4em}"
    "button{border-radius:8px}"
    "</style>"
  );

  // Set static IP for AP mode
  IPAddress apIP(192, 168, 4, 1);
  IPAddress apGateway(192, 168, 4, 1);
  IPAddress apSubnet(255, 255, 255, 0);
  wm.setAPStaticIPConfig(apIP, apGateway, apSubnet);

  // Android captive portal fix: register handlers for probe URLs so Android
  // detects the portal properly (Android 10+ sends probes to these URLs)
  wm.setWebServerCallback([&wm]() {
    auto redirect = [&wm]() {
      wm.server->sendHeader("Location", "http://192.168.4.1/", true);
      wm.server->send(302, "text/plain", "");
    };
    // Android probes
    wm.server->on("/generate_204", HTTP_GET, redirect);
    wm.server->on("/gen_204", HTTP_GET, redirect);
    // Google / Microsoft connectivity check
    wm.server->on("/connecttest.txt", HTTP_GET, redirect);
    // Apple captive portal detection
    wm.server->on("/hotspot-detect.html", HTTP_GET, redirect);
    // Microsoft NCSI
    wm.server->on("/ncsi.txt", HTTP_GET, redirect);
    // Firefox captive portal detection
    wm.server->on("/canonical.html", HTTP_GET, redirect);
    wm.server->on("/success.txt", HTTP_GET, redirect);
  });

  // Pre-populate custom parameters with current values
  if (strlen(config.ha_url) > 0) {
    custom_ha_url.setValue(config.ha_url, 128);
  }
  uint32_t refresh_minutes = hasConfig ? (config.refresh_interval / 60) : 15;
  snprintf(refresh_interval_str, sizeof(refresh_interval_str), "%lu", (unsigned long)refresh_minutes);
  custom_refresh_interval.setValue(refresh_interval_str, 8);

  // Add advanced parameters (shown on separate "Setup" page)
  wm.addParameter(&custom_ha_url);
  wm.addParameter(&custom_refresh_interval);

  // Set callback for when config is saved
  wm.setSaveParamsCallback(saveParamsCallback);

  // AP name and config URL for QR codes
  const char* apName = SETUP_AP_NAME;
  const char* configUrl = "http://192.168.4.1";

  // Suspend watchdog during WiFi connect (can block for minutes)
  esp_task_wdt_delete(NULL);

  // Try to connect, or start config portal
  // Note: HTTPS redirect on port 443 starts automatically via setAPCallback
  // when the AP comes up, to fix Android 12+ captive portal detection.
  // A device that has never been fully configured has someone standing at
  // it, so its error screens appear at the first failure rather than the fifth.
  bool settingUp = !config.configured;

  bool connected = false;
  if (forceSetup) {
    // The setup screen is about to replace whatever is on the panel. Forget
    // the calendar's fingerprint first (so the next check-in redraws it even
    // if the device is reset while the portal is open), and forget any error
    // screen: someone is at the device, and a problem that persists after
    // setup must be shown again.
    cache_clear();
    cache.etag[0] = '\0';
    cache.display_valid = false;
    error_state_record_success(&errorState);

    display_show_setup_screen(apName, configUrl);
    connected = wm.startConfigPortal(apName);
    stopHttpsRedirect();
  } else if (hasConfig || wm.getWiFiIsSaved()) {
    Serial.println("Attempting WiFi connection...");
    wm.setEnableConfigPortal(false);
    connected = wm.autoConnect(apName);
    if (!connected) {
      // The network layer follows the same policy as the others: a failure
      // is silent (the calendar stays up, quick retry) until it has lasted
      // long enough; then the error screen is drawn once, with the setup
      // network open for ten minutes so the WiFi settings can be changed.
      error_state_record_failure(&errorState, PROBLEM_WIFI_FAILED);
      Serial.printf("WiFi connection failed (consecutive failures: %lu)\n",
                    (unsigned long)errorState.failures);

      if (error_should_draw_screen(&errorState, PROBLEM_WIFI_FAILED, settingUp)) {
        String savedSsid = wm.getWiFiSSID(true);
        // Watchdog back on for the refresh: a hung display must reset the
        // device rather than drain the battery awake. (The screen is marked
        // shown before drawing, so that reset leads to quiet retries.)
        esp_task_wdt_add(NULL);
        bool drawn = showErrorScreen(PROBLEM_WIFI_FAILED, savedSsid.c_str());
        esp_task_wdt_delete(NULL);  // The portal blocks for minutes
        if (drawn) {
          Serial.println("Opening the setup network...");
          wm.setConfigPortalTimeout(ERROR_RECOVERY_UI_WINDOW_S);
          connected = wm.startConfigPortal(apName);
          stopHttpsRedirect();
        }
      }
      if (!connected) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        enterDeepSleep(error_retry_delay(errorState.failures, PROBLEM_WIFI_FAILED));
        return;
      }
      // Reconfigured through the portal; the error screen is on the panel
      // and its fingerprint was cleared, so the calendar redraws below.
      Serial.println("WiFi reconfigured through the setup network");
    }
  } else {
    Serial.println("No config found, starting setup portal...");
    display_show_setup_screen(apName, configUrl);
    connected = wm.startConfigPortal(apName);
    stopHttpsRedirect();
  }

  // Re-enable watchdog now that WiFi is done
  esp_task_wdt_add(NULL);

  if (!connected) {
    // The setup portal timed out (first-time setup, or BOOT held). The setup
    // screen is still on the panel and says what to do; try again later.
    Serial.println("Setup portal closed without a WiFi connection");
    display_sleep();
    enterDeepSleep(300);
    return;
  }

  // The setup page may just have changed the HA address
  settingUp = !config.configured;

  esp_task_wdt_reset();
  markStage(STAGE_WIFI_CONNECTED);
  Serial.println("WiFi connected!");
  Serial.printf("IP: %s\n", WiFi.localIP().toString().c_str());

  // Start mDNS and advertise our service so HA's zeroconf can discover us
  String mac = getDeviceMac();
  String hostname = "eink-cal-" + mac.substring(mac.length() - 5);
  if (MDNS.begin(hostname.c_str())) {
    MDNS.addService("eink-calendar", "tcp", 80);
    MDNS.addServiceTxt("eink-calendar", "tcp", "mac", mac.c_str());
    MDNS.addServiceTxt("eink-calendar", "tcp", "fw", FIRMWARE_VERSION);
    Serial.println("mDNS started, advertising _eink-calendar._tcp");
  } else {
    Serial.println("mDNS failed to start");
  }

  // From here on, every way this boot can fail is named as a Problem and
  // handled by one policy (error_policy.h): failBoot() decides the retry
  // delay and whether to draw an error screen.

  Problem problem = PROBLEM_NONE;

  // Step 1: Discover HA and announce (or use saved config)
  // Re-announce if missing the error endpoint (added in firmware 1.1.4)
  if (hasEndpoints && endpoints.error[0] == '\0') {
    Serial.println("Error endpoint missing — re-announcing to get updated endpoints");
    hasEndpoints = false;
  }
  if (!config.discovered || !hasEndpoints) {
    bool haFound = true;
    problem = discoverAndAnnounce(&haFound);

    if (!haFound) {
      // First-time setup with no HA on the network and no address to retry.
      // Ask for one with a form on our WiFi IP — once: later boots keep
      // looking for HA quietly, backing off, with that screen left up.
      error_state_record_failure(&errorState, PROBLEM_HA_NO_ANSWER);
      bool submitted = false;
      if (errorState.shown_problem != PROBLEM_HA_NO_ANSWER) {
        error_state_mark_shown(&errorState, PROBLEM_HA_NO_ANSWER);
        submitted = promptForHaUrl();
        display_sleep();
      }
      if (!submitted) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        enterDeepSleep(error_retry_delay(errorState.failures, PROBLEM_HA_NO_ANSWER));
        return;
      }
      // An address was entered: it is a fresh start
      error_state_record_success(&errorState);
      problem = discoverAndAnnounce(&haFound);
    }
  }

  // Step 2: Check for calendar updates and refresh display
  if (problem == PROBLEM_NONE) {
    markStage(STAGE_ANNOUNCED);
    if (!updateCalendar(&problem) && problem == PROBLEM_NONE) {
      // A local fault (memory, filesystem): nothing the user can act on and
      // no screen for it, but it still counts toward the retry back-off.
      failBoot(PROBLEM_NONE, settingUp);
      return;
    }
  }

  // Step 3: Before giving up on this boot, try the automatic recovery the
  // policy prescribes (find HA again, or announce again).
  if (problem != PROBLEM_NONE && !attemptRecovery(&problem)) {
    failBoot(problem, settingUp);
    return;
  }

  error_state_record_success(&errorState);

  // Disconnect WiFi to save power
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  // Enter deep sleep
  enterDeepSleep(effectiveSleepSeconds(commandedSleepSeconds, config.refresh_interval));
}

void loop() {
  // Never reached - we use deep sleep
}

/**
 * Get device MAC address as a string (AA:BB:CC:DD:EE:FF)
 */
String getDeviceMac() {
  // Read from efuse rather than WiFi.macAddress(): that only works once the
  // WiFi driver is up, and before then leaves the buffer untouched — the boot
  // banner used to print stack garbage in the leading bytes.
  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(macStr);
}

/**
 * Get device display name
 */
String getDeviceName() {
  String mac = getDeviceMac();
  return String(DEVICE_NAME_PREFIX) + "-" + mac.substring(mac.length() - 5);
  // e.g., "EinkCal-EE:FF"
}

/**
 * Remember the details of a failed request (for the error screen's "Code:"
 * line) and name the problem behind it.
 */
Problem noteRequestFailure(RequestKind kind, int httpCode, const RequestFailure& failure) {
  failureHttpCode = httpCode;
  failureDetail = failure;
  return error_classify_request(kind, failure.dns_failed, httpCode, failure.tls_error);
}

/**
 * Announce this device to one Home Assistant instance.
 *
 * Returns PROBLEM_NONE when HA has the device configured — its address,
 * entry id and endpoints are then saved. Otherwise returns the problem.
 *
 * @param adopt  Keep this address even though the device isn't configured
 *               there yet (so the next boots poll the same instance). False
 *               when merely probing an instance found on the network: the
 *               stored address is only replaced by an HA that knows us.
 */
Problem announceTo(const char* ha_url, bool adopt) {
  String mac = getDeviceMac();
  String name = getDeviceName();

  Serial.printf("Announcing to %s...\n", ha_url);

  AnnounceResponse resp = http_announce(ha_url, mac.c_str(),
                                         name.c_str(), FIRMWARE_VERSION);

  if (resp.status == ANNOUNCE_CONFIGURED) {
    strncpy(config.ha_url, ha_url, sizeof(config.ha_url) - 1);
    config.ha_url[sizeof(config.ha_url) - 1] = '\0';
    strncpy(config.entry_id, resp.entry_id, sizeof(config.entry_id) - 1);
    config.entry_id[sizeof(config.entry_id) - 1] = '\0';
    config.refresh_interval = max(resp.refresh_interval, (uint32_t)1) * 60;  // Convert to seconds (floor: 1 min)
    config.discovered = true;
    config.configured = true;
    config_save(&config);

    endpoints = resp.endpoints;
    endpoints_save(&endpoints);

    if (resp.ota.available) {
      Serial.printf("OTA update available: v%s (%u bytes) at %s\n",
                    resp.ota.version, resp.ota.size, resp.ota.url);
    }

    Serial.println("Device configured in Home Assistant!");
    return PROBLEM_NONE;
  }

  Problem problem;
  if (resp.status == ANNOUNCE_PENDING) {
    Serial.println("Waiting for user to configure device in HA...");
    failureHttpCode = resp.http_code;
    failureDetail = {};
    problem = PROBLEM_AWAITING_SETUP;
  } else {
    // ANNOUNCE_NOT_INSTALLED (404) and ANNOUNCE_ERROR both classify by status
    problem = noteRequestFailure(REQUEST_ANNOUNCE, resp.http_code, resp.failure);
    Serial.printf("Announce failed (HTTP %d): %s\n", resp.http_code,
                  error_problem_name(problem));
  }

  // HA answered here but doesn't have us (yet): keep polling this instance,
  // through the announce path, until it does.
  if (adopt && error_layer(problem) == LAYER_INTEGRATION) {
    strncpy(config.ha_url, ha_url, sizeof(config.ha_url) - 1);
    config.ha_url[sizeof(config.ha_url) - 1] = '\0';
    config.discovered = false;
    config_save(&config);
  }
  return problem;
}

/**
 * Base URL of the i-th Home Assistant instance from the last mDNS query.
 */
String mdnsInstanceUrl(int i) {
  // Prefer base_url from TXT record (respects user's configured hostname/HTTPS)
  String baseUrl = MDNS.txt(i, "base_url");
  if (baseUrl.length() == 0) {
    baseUrl = MDNS.txt(i, "internal_url");
  }
  if (baseUrl.length() > 0) {
    if (baseUrl.endsWith("/")) baseUrl.remove(baseUrl.length() - 1);
    return baseUrl;
  }
  // Fallback to IP + port
  return "http://" + MDNS.address(i).toString() + ":" + String(MDNS.port(i));
}

/**
 * Query mDNS for Home Assistant instances. Returns how many were found.
 * Retries up to 3 times — the first query can fail if the network stack
 * hasn't fully settled after WiFi connect.
 */
int queryHomeAssistantInstances() {
  int n = 0;
  for (int attempt = 1; attempt <= 3; attempt++) {
    n = MDNS.queryService("home-assistant", "tcp");
    if (n > 0) break;
    Serial.printf("mDNS attempt %d/3: no results, retrying in 1s...\n", attempt);
    delay(1000);
  }
  return n;
}

/**
 * Announce to the stored Home Assistant address, or — on first setup, when
 * there is none — to each instance discovered via mDNS.
 *
 * Returns PROBLEM_NONE once configured, otherwise the problem. *haFound is
 * set false only when there is no address and mDNS found nothing to try.
 */
Problem discoverAndAnnounce(bool* haFound) {
  *haFound = true;

  // If we already have a URL (override or previously discovered), try it directly
  if (strlen(config.ha_url) > 0) {
    return announceTo(config.ha_url, true);
  }

  Serial.println("Discovering Home Assistant via mDNS...");
  int n = queryHomeAssistantInstances();
  if (n == 0) {
    Serial.println("No Home Assistant found via mDNS after 3 attempts");
    *haFound = false;
    return PROBLEM_HA_NO_ANSWER;
  }

  Serial.printf("Found %d Home Assistant instance(s)\n", n);

  Problem problem = PROBLEM_HA_NO_ANSWER;
  for (int i = 0; i < n; i++) {
    String url = mdnsInstanceUrl(i);
    if (!validateHaUrl(url.c_str())) {
      continue;
    }
    Serial.printf("Trying instance %d: %s\n", i + 1, url.c_str());

    problem = announceTo(url.c_str(), true);
    // Configured, or adopted while it waits for the user: stop trying others
    if (problem == PROBLEM_NONE || strlen(config.ha_url) > 0) {
      return problem;
    }
  }

  // Instances were found but none answered usefully. Without an address to
  // retry there is nothing to show an error about: treat it as not found,
  // which leads to the address form.
  *haFound = false;
  return problem;
}

/**
 * Home Assistant stopped answering at the stored address: look for it again
 * on the network. Switches to a different address only if the instance
 * there already has this device configured — never to an unknown HA.
 *
 * Returns true if a new address was adopted.
 */
bool rediscoverHomeAssistant() {
  Serial.println("Looking for Home Assistant again via mDNS...");
  int n = queryHomeAssistantInstances();
  for (int i = 0; i < n; i++) {
    String url = mdnsInstanceUrl(i);
    if (!validateHaUrl(url.c_str()) || url == config.ha_url) {
      continue;
    }
    esp_task_wdt_reset();  // Each probe can take a full connect timeout
    Serial.printf("Found Home Assistant at a different address: %s\n", url.c_str());
    if (announceTo(url.c_str(), false) == PROBLEM_NONE) {
      Serial.println("It knows this device — switching to that address");
      return true;
    }
  }
  return false;
}

/**
 * Run the automatic recovery the policy prescribes for this problem, and if
 * it changes anything, try the calendar update again in the same boot.
 *
 * Returns true if the boot ended up succeeding. Otherwise *problem is the
 * problem to report, which may differ from the one passed in — including
 * PROBLEM_NONE when the retry hit a local fault.
 */
bool attemptRecovery(Problem* problemInOut) {
  const Problem problem = *problemInOut;
  // The policy decides on the failure count *including* this boot's failure,
  // which failBoot() hasn't recorded yet.
  ErrorState upcoming = errorState;
  error_state_record_failure(&upcoming, problem);

  // Keep the original failure's details in case recovery doesn't help
  const int originalHttpCode = failureHttpCode;
  const RequestFailure originalDetail = failureDetail;

  bool retry = false;
  switch (error_recovery_step(&upcoming, problem)) {
    case RECOVERY_REDISCOVER:
      retry = rediscoverHomeAssistant();
      break;
    case RECOVERY_REANNOUNCE: {
      Problem announced = announceTo(config.ha_url, true);
      if (announced != PROBLEM_NONE) {
        *problemInOut = announced;  // e.g. now awaiting setup: more precise
        return false;
      }
      retry = true;
      break;
    }
    default:
      break;
  }

  if (!retry) {
    failureHttpCode = originalHttpCode;
    failureDetail = originalDetail;
    return false;
  }

  Serial.println("Recovery succeeded — retrying the calendar update");
  return updateCalendar(problemInOut);
}

/**
 * First-time setup when no Home Assistant was found: show a QR code pointing
 * at this device and serve a form to enter the HA URL.
 * Returns true if the user submitted a URL (saved to config), false on timeout.
 */
bool promptForHaUrl() {
  String formUrl = "http://" + WiFi.localIP().toString();

  // Show QR code on display pointing to our IP
  display_show_ha_config_screen(formUrl.c_str());

  // No address to probe yet: just wait for the user
  return serveHaUrlForm(ERROR_RECOVERY_UI_WINDOW_S * 1000UL, false) == FORM_SUBMITTED;
}

/**
 * Serve a web form on the current WiFi IP so the user can enter the HA URL.
 * Blocks until submission or timeout; the caller is responsible for having
 * put the address on the panel.
 *
 * @param probeHomeAssistant  Also try the stored address once a minute, and
 *        stop as soon as it answers. The form is offered because HA is
 *        unreachable — but most outages end by themselves, and without this
 *        the device would sit on the form for the whole window while HA is
 *        already back.
 */
FormOutcome serveHaUrlForm(unsigned long timeoutMs, bool probeHomeAssistant) {
  Serial.printf("Starting HA URL config server at http://%s\n",
                WiFi.localIP().toString().c_str());

  WebServer server(80);
  volatile bool submitted = false;
  // When the form was last loaded (0 = never): someone may be typing
  unsigned long lastFormLoad = 0;

  // Serve the config form
  server.on("/", HTTP_GET, [&server, &lastFormLoad]() {
    lastFormLoad = millis() | 1;
    const UiText* t = ui_text();
    String page =
      "<!DOCTYPE html><html><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>E-Ink Calendar</title>"
      "<style>"
      "body{font-family:sans-serif;max-width:480px;margin:40px auto;padding:0 20px}"
      "h1{font-size:1.4em}input[type=url]{width:100%;padding:12px;font-size:1em;"
      "box-sizing:border-box;margin:8px 0}button{background:#03a9f4;color:#fff;"
      "border:none;padding:14px 24px;font-size:1em;cursor:pointer;width:100%}"
      ".error{color:#d32f2f;font-size:0.9em;margin:4px 0;display:none}"
      "</style></head><body>";
    page += String("<h1>") + t->web_form_heading + "</h1>";
    page += String("<p>") + t->web_form_intro + "</p>";
    page += String("<p>") + t->web_form_prompt + "</p>";
    page +=
      "<form method='POST' action='/save' onsubmit='return check()'>"
      "<input type='url' id='ha_url' name='ha_url' placeholder='http://homeassistant.local:8123' "
      "maxlength='127' required autofocus>"
      "<div class='error' id='err'></div>";
    page += String("<br><button type='submit'>") + t->web_form_save + "</button>";
    // The messages go in double-quoted JS strings: translations contain
    // apostrophes (ui_text.h guarantees they contain no double quote).
    page +=
      "</form>"
      "<script>"
      "function fail(m){var e=document.getElementById('err');"
      "e.textContent=m;e.style.display='block';return false;}"
      "function check(){"
      "var u=document.getElementById('ha_url').value.trim();";
    page += String("if(!u)return fail(\"") + t->web_form_err_required + "\");";
    page += String("if(u.indexOf('http://')!==0&&u.indexOf('https://')!==0)return fail(\"") +
            t->web_form_err_scheme + "\");";
    page += String("if(u.length>127)return fail(\"") + t->web_form_err_too_long + "\");";
    page +=
      "document.getElementById('err').style.display='none';return true;}"
      "</script>"
      "</body></html>";
    server.send(200, "text/html", page);
  });

  server.on("/save", HTTP_POST, [&server, &submitted]() {
    String url = server.arg("ha_url");
    url.trim();

    // Remove trailing slash
    if (url.endsWith("/")) url.remove(url.length() - 1);

    if (!validateHaUrl(url.c_str())) {
      Serial.printf("Invalid HA URL rejected: '%s'\n", url.c_str());
      const UiText* t = ui_text();
      String page =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<style>body{font-family:sans-serif;max-width:480px;margin:40px auto;padding:0 20px}"
        ".error{color:#d32f2f}</style>"
        "</head><body>";
      page += String("<h1 class='error'>") + t->web_invalid_heading + "</h1>";
      page += String("<p>") + t->web_invalid_body + "</p>";
      page += String("<p><a href='/'>") + t->web_invalid_back + "</a></p></body></html>";
      server.send(400, "text/html", page);
      return;
    }

    strncpy(config.ha_url, url.c_str(), sizeof(config.ha_url) - 1);
    config.ha_url[sizeof(config.ha_url) - 1] = '\0';
    config.discovered = false;
    // A new address is a fresh setup: someone is at the device, so if it
    // doesn't work either, say so at the first failure (see settingUp).
    config.configured = false;
    config_save(&config);
    cache_clear();

    Serial.printf("HA URL saved: %s\n", config.ha_url);

    const UiText* t = ui_text();
    String page =
      "<!DOCTYPE html><html><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<style>body{font-family:sans-serif;max-width:480px;margin:40px auto;padding:0 20px}</style>"
      "</head><body>";
    page += String("<h1>") + t->web_saved_heading + "</h1>";
    page += String("<p>") + t->web_saved_body + "</p></body></html>";
    server.send(200, "text/html", page);

    submitted = true;
  });

  server.begin();
  Serial.println("Config server started, waiting for user input...");

  // Disable watchdog — we're waiting for user interaction
  esp_task_wdt_delete(NULL);

  // Wait for submission or timeout
  const unsigned long PROBE_INTERVAL_MS = 60000;
  unsigned long start = millis();
  unsigned long lastProbe = start;
  bool haAnswered = false;
  while (!submitted && (millis() - start < timeoutMs)) {
    server.handleClient();
    delay(10);

    // The page doesn't respond during a probe (up to one request timeout)
    // ...and is skipped while someone has the form open: a restart would
    // throw away the address they are typing.
    const bool formInUse = lastFormLoad != 0 && millis() - lastFormLoad < 180000;
    if (probeHomeAssistant && !formInUse && millis() - lastProbe >= PROBE_INTERVAL_MS) {
      if (homeAssistantAnswers()) {
        haAnswered = true;
        break;
      }
      lastProbe = millis();
    }
  }

  server.stop();
  esp_task_wdt_add(NULL);

  if (submitted) {
    Serial.println("User submitted HA URL");
    return FORM_SUBMITTED;
  }
  if (haAnswered) {
    Serial.println("Home Assistant answers again");
    return FORM_HA_ANSWERED;
  }

  Serial.println("Config server timed out");
  return FORM_TIMED_OUT;
}

/**
 * Whether Home Assistant answers at the stored address: an announce that
 * gets an HTTP 200 back. Announcing is what every boot may do anyway, needs
 * no authentication, and proves name lookup, connection, TLS and HA itself.
 */
bool homeAssistantAnswers() {
  String mac = getDeviceMac();
  String name = getDeviceName();
  AnnounceResponse resp = http_announce(config.ha_url, mac.c_str(),
                                         name.c_str(), FIRMWARE_VERSION);
  return resp.http_code == 200;
}

// Handle for the HTTPS redirect background task
static TaskHandle_t httpsTaskHandle = NULL;
static volatile bool httpsTaskRunning = false;

/**
 * Background task that accepts TCP connections on port 443 and sends HTTP 302
 * redirects. Runs on core 0 so it works while WiFiManager blocks on core 1.
 */
static void httpsRedirectTask(void* param) {
  while (httpsTaskRunning) {
    WiFiClient client = httpsRedirectServer.accept();
    if (client) {
      // Wait briefly for data (Android sends a TLS ClientHello, we ignore it)
      unsigned long start = millis();
      while (client.connected() && !client.available() && millis() - start < 200) {
        delay(1);
      }
      // Drain any incoming data
      while (client.available()) client.read();

      // Send HTTP 302 redirect — this isn't valid TLS, but Android's captive
      // portal detector accepts it and triggers the portal popup
      client.print(
        "HTTP/1.1 302 Found\r\n"
        "Location: http://192.168.4.1/\r\n"
        "Content-Length: 0\r\n"
        "Connection: close\r\n\r\n"
      );
      client.stop();
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  vTaskDelete(NULL);
}

/**
 * Start TCP listener on port 443 for Android 12+ captive portal detection.
 * Android sends HTTPS probes; without a listener, the connection is refused
 * and Android shows "no internet" instead of the captive portal prompt.
 * Runs as a background task on core 0 since WiFiManager blocks the main loop.
 */
void startHttpsRedirect() {
  httpsRedirectServer.begin();
  httpsTaskRunning = true;
  xTaskCreatePinnedToCore(httpsRedirectTask, "https443", 4096, NULL, 1, &httpsTaskHandle, 0);
  Serial.println("HTTPS redirect listener started on port 443");
}

void stopHttpsRedirect() {
  httpsTaskRunning = false;
  if (httpsTaskHandle) {
    vTaskDelay(pdMS_TO_TICKS(100));  // Let the task exit cleanly
    httpsTaskHandle = NULL;
  }
  httpsRedirectServer.stop();
}

/**
 * Callback when WiFiManager saves parameters
 */
void saveParamsCallback() {
  Serial.println("WiFiManager params saved");

  // Get HA URL override from custom parameter
  const char* url = custom_ha_url.getValue();
  if (url && strlen(url) > 0) {
    if (validateHaUrl(url)) {
      strncpy(config.ha_url, url, sizeof(config.ha_url) - 1);
      config.ha_url[sizeof(config.ha_url) - 1] = '\0';
      Serial.printf("HA URL override: %s\n", config.ha_url);
    } else {
      Serial.printf("Invalid HA URL rejected: '%s'\n", url);
    }
  }

  // Get refresh interval from custom parameter (in minutes, convert to seconds)
  const char* refresh_str = custom_refresh_interval.getValue();
  if (refresh_str && strlen(refresh_str) > 0) {
    int minutes = atoi(refresh_str);
    if (minutes >= 1 && minutes <= 1440) {
      config.refresh_interval = minutes * 60;
      Serial.printf("Refresh interval: %d minutes (%d seconds)\n", minutes, config.refresh_interval);
    } else {
      config.refresh_interval = DEFAULT_REFRESH_INTERVAL;
      Serial.printf("Invalid refresh interval, using default: %d seconds\n", DEFAULT_REFRESH_INTERVAL);
    }
  } else {
    config.refresh_interval = DEFAULT_REFRESH_INTERVAL;
  }

  // Reset discovery state so we re-announce. A changed address is a fresh
  // setup: if it doesn't work, say so at the first failure (see settingUp).
  config.discovered = false;
  config.configured = false;

  // Save to NVS
  config_save(&config);

  // Clear cached ETag so we refresh on next check
  cache_clear();
  Serial.println("Cache cleared - will refresh display on next check");
}

/**
 * This boot failed. The one exit for every failure: count it, draw the
 * problem's error screen if the policy says it is due, and sleep for the
 * policy's retry delay. Does not return to the caller's flow (deep sleep).
 *
 * @param problem     What failed, or PROBLEM_NONE for a local fault with no
 *                    screen of its own (it still backs off the retries).
 * @param settingUp   The device has never been fully configured.
 */
void failBoot(Problem problem, bool settingUp) {
  error_state_record_failure(&errorState, problem);
  Serial.printf("Boot failed: %s (consecutive failures: %lu)\n",
                error_problem_name(problem), (unsigned long)errorState.failures);

  if (error_should_draw_screen(&errorState, problem, settingUp)) {
    showErrorScreen(problem);  // If it can't be drawn, a later boot retries
  }

  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  enterDeepSleep(error_retry_delay(errorState.failures, problem));
}

/**
 * Draw the error screen for a problem, and where the fix is to change the
 * Home Assistant address, serve the form for it. Returns false if nothing
 * could be drawn.
 *
 * @param wifiSsid  Network name to show; defaults to the connected one
 *                  (pass the saved name when the connection itself failed).
 */
bool showErrorScreen(Problem problem, const char* wifiSsid) {
  // Gather what the screen says while WiFi is still up
  String ssid = wifiSsid ? String(wifiSsid) : WiFi.SSID();
  String ip = WiFi.localIP().toString();

  ErrorContext ctx = {};
  ctx.problem = problem;
  ctx.http_code = failureHttpCode;
  ctx.tls_error = failureDetail.tls_error;
  ctx.reply_text = failureDetail.reply_text;
  ctx.wifi_ssid = ssid.c_str();
  ctx.device_ip = ip.c_str();
  ctx.ha_url = config.ha_url;
  ctx.setup_ap_name = SETUP_AP_NAME;

  // Static: ~1 KB, too much for the stack next to the TLS buffers
  static ErrorScreen screen;
  error_screen_build(&ctx, &screen);
  Serial.printf("Showing error screen: %s / %s\n", screen.title, screen.code);

  // The calendar is about to be overwritten: forget its fingerprint, so the
  // first successful check-in redraws it instead of answering "unchanged".
  cache_clear();
  cache.etag[0] = '\0';
  cache.display_valid = false;

  // Mark it shown *before* drawing. The 37 s refresh is the likeliest moment
  // for a weak battery to brown out; if it does, the next boot must not try
  // to draw again (errorState survives that reset — see its declaration).
  error_state_mark_shown(&errorState, problem);

  const bool serveForm = error_recovery_ui(problem) == RECOVERY_UI_HA_URL_FORM;
  if (!serveForm) {
    // Radio off for the refresh, as for the calendar itself
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }

  esp_task_wdt_reset();
  if (!display_show_error_screen(&screen)) {
    // Nothing was drawn: let a later boot try again
    error_state_mark_shown(&errorState, PROBLEM_NONE);
    return false;
  }
  display_sleep();
  esp_task_wdt_reset();

  if (serveForm) {
    // The screen's QR code points at this form for the next ten minutes
    switch (serveHaUrlForm(ERROR_RECOVERY_UI_WINDOW_S * 1000UL, true)) {
      case FORM_SUBMITTED:
        // New address saved: start over with it, as a fresh setup
        error_state_record_success(&errorState);
        delay(500);
        ESP.restart();
        break;
      case FORM_HA_ANSWERED:
        // The outage ended by itself: run a normal boot now. The error
        // state is kept — only a completed check-in is a success — and the
        // cleared fingerprint makes that boot redraw the calendar.
        delay(500);
        ESP.restart();
        break;
      case FORM_TIMED_OUT:
        break;
    }
  }
  return true;
}

/**
 * Check server for updates and refresh display if needed.
 * Returns true on success (or no change), false on failure.
 *
 * On failure, *problem names what went wrong with Home Assistant or the
 * integration; it stays PROBLEM_NONE for a local fault (memory, filesystem).
 */
bool updateCalendar(Problem* problem) {
  *problem = PROBLEM_NONE;
  Serial.println("Checking for calendar updates...");
  Serial.printf("HA URL: %s\n", config.ha_url);

  String mac = getDeviceMac();

  // Sync state with HA — sends ETag + firmware version + boot diagnostics,
  // gets back what changed
  FetchResponse checkResponse = http_check_calendar(
    config.ha_url, endpoints.check, cache.etag, mac.c_str(), FIRMWARE_VERSION,
    &diagnostics);

  // Flush any error from a previous boot that couldn't be reported at the time.
  // Must come after the check — HA clears the device error on each check-in.
  flushPendingError(mac.c_str());

  // HA commands the sleep interval on every check-in, and varies it (quiet
  // hours, automations). Held in RTC memory for this cycle only — see
  // commandedSleepSeconds. The > 0 guard already excludes zero and the -1
  // "header absent" sentinel, so no floor is needed.
  if (checkResponse.refresh_interval > 0) {
    uint32_t commanded = checkResponse.refresh_interval * 60;
    if (commanded != commandedSleepSeconds) {
      Serial.printf("Sleep interval commanded: %lu -> %d minutes\n",
                    (unsigned long)(commandedSleepSeconds / 60),
                    checkResponse.refresh_interval);
    }
    commandedSleepSeconds = commanded;
  }

  if (checkResponse.result == FETCH_ERROR) {
    *problem = noteRequestFailure(REQUEST_CHECK, checkResponse.http_code,
                                  checkResponse.failure);
    Serial.printf("Check failed with HTTP %d: %s\n", checkResponse.http_code,
                  error_problem_name(*problem));
    // Only worth reporting to HA if HA is there to hear it
    if (error_layer(*problem) == LAYER_INTEGRATION) {
      char details[64];
      snprintf(details, sizeof(details), "HTTP %d", checkResponse.http_code);
      http_report_error(config.ha_url, endpoints.error, mac.c_str(),
                        "check_failed", details);
    }
    return false;
  }

  // Apply OTA firmware update if available (before bitmap download)
  if (checkResponse.ota.available) {
    if (otaFailCount >= OTA_MAX_RETRIES) {
      Serial.printf("OTA: skipping — %d consecutive failures, waiting for new version\n",
                    otaFailCount);
    } else {
      Serial.println("Applying OTA firmware update...");
      otaFailCount++;  // Increment BEFORE attempt — if we crash, this persists
      if (!http_ota_update(config.ha_url, checkResponse.ota.url,
                           mac.c_str(), checkResponse.ota.size)) {
        Serial.printf("OTA update failed (attempt %d/%d), continuing with calendar update\n",
                      otaFailCount, OTA_MAX_RETRIES);
      }
      // If OTA succeeded, ESP.restart() was called and we never reach here
    }
  } else {
    // No OTA available — reset failure counter (new firmware version may fix things)
    otaFailCount = 0;
  }

  markStage(STAGE_CHECKED);

  if (checkResponse.result == FETCH_NOT_MODIFIED) {
    Serial.println("Calendar unchanged, skipping display refresh");
    return true;
  }

  esp_task_wdt_reset();

  // Calendar has changed, download all chunks
  Serial.println("Calendar changed, downloading...");

  // Allocate single buffer for download+send
  chunk_buffer = (uint8_t*)malloc(CHUNK_BUFFER_SIZE);
  if (!chunk_buffer) {
    Serial.println("Failed to allocate chunk buffer!");
    http_report_error(config.ha_url, endpoints.error, mac.c_str(),
                      "memory_alloc_failed", "chunk buffer");
    return false;
  }

  if (!LittleFS.begin(true)) {
    Serial.println("LittleFS mount failed!");
    http_report_error(config.ha_url, endpoints.error, mac.c_str(),
                      "littlefs_mount_failed", NULL);
    free(chunk_buffer);
    return false;
  }
  Serial.printf("LittleFS: total=%u, used=%u\n", LittleFS.totalBytes(), LittleFS.usedBytes());

  bool success = true;
  const char* failedEndpoint = NULL;

  // The new fingerprint, kept aside until every chunk has arrived: a retry
  // later in this boot must not present it for an image never downloaded.
  char downloadedEtag[sizeof(cache.etag)] = "";

  const char* chunk_endpoints[] = {
    endpoints.black_top, endpoints.black_bottom,
    endpoints.red_top,   endpoints.red_bottom,
  };
  const char* chunk_files[] = {
    "/bk1.bin", "/bk2.bin", "/rd1.bin", "/rd2.bin",
  };

  // --- Phase 1: Download all chunks to LittleFS ---

  for (int i = 0; i < 4 && success; i++) {
    FetchResponse resp = http_fetch_chunk(config.ha_url, chunk_endpoints[i],
                                          "", mac.c_str(), chunk_buffer, CHUNK_BUFFER_SIZE);
    if (resp.result != FETCH_OK) {
      *problem = noteRequestFailure(REQUEST_DOWNLOAD, resp.http_code, resp.failure);
      success = false;
      failedEndpoint = chunk_endpoints[i];
      break;
    }
    if (i == 0 && resp.new_etag[0] != '\0') {
      strncpy(downloadedEtag, resp.new_etag, sizeof(downloadedEtag) - 1);
      downloadedEtag[sizeof(downloadedEtag) - 1] = '\0';
    }
    if (resp.bytes_read != CHUNK_BUFFER_SIZE) {
      Serial.printf("ERROR: chunk %s size mismatch: got %zu, expected %d\n",
                    chunk_endpoints[i], resp.bytes_read, CHUNK_BUFFER_SIZE);
      *problem = noteRequestFailure(REQUEST_DOWNLOAD, resp.http_code, resp.failure);
      success = false;
      failedEndpoint = chunk_endpoints[i];
      break;
    }
    File f = LittleFS.open(chunk_files[i], FILE_WRITE);
    if (!f) {
      Serial.printf("LittleFS open failed: %s\n", chunk_files[i]);
      success = false;
      failedEndpoint = chunk_endpoints[i];
      break;
    }
    size_t written = f.write(chunk_buffer, resp.bytes_read);
    if (written != resp.bytes_read) {
      Serial.printf("LittleFS write failed: %s (wrote %zu / %zu, total=%u, used=%u)\n",
                    chunk_files[i], written, resp.bytes_read,
                    LittleFS.totalBytes(), LittleFS.usedBytes());
      if (f) f.close();
      success = false;
      failedEndpoint = chunk_endpoints[i];
      break;
    }
    f.close();
    esp_task_wdt_reset();
  }

  if (!success) {
    Serial.printf("Download failed for %s\n", failedEndpoint);
    http_report_error(config.ha_url, endpoints.error, mac.c_str(),
                      "download_failed", failedEndpoint);
    free(chunk_buffer);
    chunk_buffer = NULL;
    LittleFS.end();
    // No redraw here: the calendar stays up and failBoot() decides whether
    // this has gone on long enough to deserve an error screen.
    return false;
  }

  if (downloadedEtag[0] != '\0') {
    strncpy(cache.etag, downloadedEtag, sizeof(cache.etag));
  }

  markStage(STAGE_DOWNLOADED);

  // --- Phase 2: Init display, read chunks from LittleFS, send ---
  // ETag is saved only after successful display refresh (see below).
  // If display refresh fails/crashes, the device re-downloads next cycle.

  // Shut down WiFi before display refresh to reduce power draw.
  // The 37-second tri-color refresh is the most power-hungry operation;
  // running it with the radio off avoids brownout on marginal supplies.
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  display_init();
  markStage(STAGE_DISPLAY_INIT);

  typedef void (*SendFunc)(const uint8_t*);
  SendFunc send_funcs[] = {
    display_send_black1, display_send_black2,
    display_send_red1,   display_send_red2,
  };

  for (int i = 0; i < 4 && success; i++) {
    File f = LittleFS.open(chunk_files[i], FILE_READ);
    if (!f || f.read(chunk_buffer, CHUNK_BUFFER_SIZE) != CHUNK_BUFFER_SIZE) {
      Serial.printf("LittleFS read failed: %s\n", chunk_files[i]);
      if (f) f.close();
      // WiFi is off — stash it so the next boot can report it
      setPendingError("littlefs_read_failed", chunk_files[i]);
      success = false;
      break;
    }
    f.close();
    send_funcs[i](chunk_buffer);
    esp_task_wdt_reset();
  }

  free(chunk_buffer);
  chunk_buffer = NULL;
  LittleFS.end();

  if (success) {
    markStage(STAGE_DISPLAY_SENT);
    Serial.println("Refreshing display...");
    display_refresh();
    markStage(STAGE_DISPLAY_REFRESHED);

    cache.display_valid = true;
    cache_save(&cache);

    Serial.println("Display updated successfully!");
  } else {
    // WiFi is off — the error was stashed in RTC memory above and will be
    // reported on the next boot. The device retries next cycle regardless,
    // since the ETag was not saved.
    Serial.println("LittleFS read failed during display update");
  }

  display_sleep();
  return success;
}

/**
 * Record how far this boot has progressed, in RTC memory.
 * If the device resets unexpectedly, the next boot reports this as the last
 * stage reached — the only visibility we have once WiFi is off for the
 * display refresh.
 */
void markStage(BootStage stage) {
  currentStage = (uint8_t)stage;
}

/**
 * Stash an error that can't be reported right now (WiFi is off during the
 * display refresh). The next boot flushes it to HA via flushPendingError().
 */
void setPendingError(const char* error, const char* details) {
  strncpy(pendingError, error, sizeof(pendingError) - 1);
  pendingError[sizeof(pendingError) - 1] = '\0';
  if (details) {
    strncpy(pendingErrorDetails, details, sizeof(pendingErrorDetails) - 1);
    pendingErrorDetails[sizeof(pendingErrorDetails) - 1] = '\0';
  } else {
    pendingErrorDetails[0] = '\0';
  }
}

/**
 * Report an error left over from a previous boot, then clear it.
 * Must be called *after* the check request: HA's check handler records a
 * check-in, which clears the current device error.
 */
void flushPendingError(const char* mac) {
  if (pendingError[0] == '\0') {
    return;
  }
  Serial.printf("Reporting deferred error: %s\n", pendingError);
  http_report_error(config.ha_url, endpoints.error, mac,
                    pendingError, pendingErrorDetails);
  pendingError[0] = '\0';
  pendingErrorDetails[0] = '\0';
}

/**
 * Enter deep sleep for specified duration
 */
/**
 * Seconds to sleep: what HA last commanded, else the NVS baseline.
 *
 * A commanded value of 0 means nothing has been commanded this power cycle
 * (RTC memory is cleared by a power-on reset), so the baseline applies.
 */
uint32_t effectiveSleepSeconds(uint32_t commanded, uint32_t fallback) {
  return commanded > 0 ? commanded : fallback;
}

void enterDeepSleep(uint32_t seconds) {
  Serial.printf("Entering deep sleep for %d seconds...\n", seconds);
  Serial.flush();

  markStage(STAGE_SLEEPING);
  lastSleepSeconds = seconds;

  // Disable watchdog before sleep
  esp_task_wdt_delete(NULL);

  esp_sleep_enable_timer_wakeup(seconds * uS_TO_S_FACTOR);
  esp_deep_sleep_start();
}

/**
 * Check if setup button is being held
 * Returns true if button is held LOW for BUTTON_HOLD_TIME_MS
 *
 * The button is BOOT (GPIO0), the ESP32 download-mode strap: held at the
 * instant power is applied, the chip enters the bootloader and this code
 * never runs. So it has to be pressed *after* power-up — and to make that
 * humanly possible, a power-on (plugging in, or the EN button) waits a few
 * seconds for the press. Deep-sleep wakes don't wait: nobody is there, and
 * it would cost battery on every cycle.
 *
 * @param poweredOn  This boot is a power-on reset
 */
bool isSetupButtonHeld(bool poweredOn) {
  const unsigned long PRESS_WINDOW_MS = 3000;
  unsigned long waitStart = millis();
  while (digitalRead(SETUP_BUTTON_PIN) == HIGH) {
    if (!poweredOn || millis() - waitStart >= PRESS_WINDOW_MS) {
      return false;
    }
    delay(20);
  }

  Serial.println("Setup button pressed, checking hold duration...");

  unsigned long startTime = millis();
  while (millis() - startTime < BUTTON_HOLD_TIME_MS) {
    if (digitalRead(SETUP_BUTTON_PIN) == HIGH) {
      Serial.println("Button released early");
      return false;
    }
    delay(50);
  }

  Serial.println("Button held - entering setup mode");
  return true;
}
