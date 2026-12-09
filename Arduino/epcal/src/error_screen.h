#ifndef EINK_CALENDAR_ERROR_SCREEN_H
#define EINK_CALENDAR_ERROR_SCREEN_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "error_policy.h"

/**
 * Error screen content — what the panel says for each Problem.
 *
 * Every problem gets the same layout, so the reader learns it once:
 *
 *   title      which layer failed
 *   status     three rows — WiFi / Home Assistant / Integration — each OK,
 *              FAILED or "not reached", so it is obvious how far the device got
 *   lines      why, and how to recover
 *   QR code    only when the fix is on the device itself (see error_recovery_ui)
 *   code       a stable identifier plus whatever raw error detail exists
 *   retry      the slowest the device will retry (it stays true while the
 *              screen is up, unlike the current step of the back-off)
 *
 * Text only: no ESP32 or display dependencies, so it is unit-testable
 * natively. display_show_error_screen() does the drawing.
 */

// Font24 is 17 px wide; with 50 px margins a 1304 px panel fits 70 characters.
#define ERROR_SCREEN_LINE_CHARS 70
// The title is drawn at double size (34 px per character): half the room.
#define ERROR_SCREEN_TITLE_CHARS 35
#define ERROR_SCREEN_MAX_LINES 7
#define ERROR_SCREEN_QR_CHARS 127

/** Facts about the failure, gathered by the caller. Strings may be NULL. */
struct ErrorContext {
  Problem problem;
  int http_code;              // HTTP status, or HTTPClient's negative code; 0 if none
  int tls_error;              // mbedTLS handshake error (negative), 0 if none
  const char* reply_text;     // Body of HA's error reply (untrusted)
  const char* wifi_ssid;      // Network joined, or the one that failed
  const char* device_ip;      // This device's address on the network
  const char* ha_url;         // Home Assistant address being tried
  const char* setup_ap_name;  // Name of the setup access point
};

struct ErrorScreen {
  char title[ERROR_SCREEN_LINE_CHARS + 1];
  char status[3][ERROR_SCREEN_LINE_CHARS + 1];
  char lines[ERROR_SCREEN_MAX_LINES][ERROR_SCREEN_LINE_CHARS + 1];
  uint8_t line_count;
  char qr_payload[ERROR_SCREEN_QR_CHARS + 1];  // Empty: no QR code
  char qr_caption[2][ERROR_SCREEN_LINE_CHARS + 1];
  char code[ERROR_SCREEN_LINE_CHARS + 1];
  char retry[ERROR_SCREEN_LINE_CHARS + 1];
};

/**
 * Append one body line, truncated to fit the panel. Lines beyond
 * ERROR_SCREEN_MAX_LINES are dropped rather than written past the array.
 */
inline void error_screen_add_line(ErrorScreen* out, const char* fmt, ...) {
  if (out->line_count >= ERROR_SCREEN_MAX_LINES) {
    return;
  }
  va_list args;
  va_start(args, fmt);
  vsnprintf(out->lines[out->line_count], sizeof(out->lines[0]), fmt, args);
  va_end(args);
  out->line_count++;
}

/**
 * Copy text for display: printable ASCII only, with any run of whitespace,
 * control or non-ASCII bytes collapsed to one space.
 *
 * Required for everything drawn that the firmware didn't write itself — HA's
 * reply, but also the network name and the address. The panel font has
 * glyphs for 0x20..0x7E only and the drawing routine doesn't range-check:
 * other bytes draw garbage or index outside the font table.
 */
inline void error_screen_sanitise(const char* in, char* out, size_t out_size) {
  size_t n = 0;
  bool pending_space = false;
  for (; in && *in && n + 1 < out_size; in++) {
    unsigned char c = (unsigned char)*in;
    if (c <= ' ' || c >= 0x7F) {
      pending_space = n > 0;
      continue;
    }
    if (pending_space && n + 2 < out_size) {
      out[n++] = ' ';
    }
    pending_space = false;
    out[n++] = (char)c;
  }
  if (out_size > 0) {
    out[n] = '\0';
  }
}

/** The "Code:" line: stable problem name, plus raw detail when there is any. */
inline void error_screen_build_code(const ErrorContext* ctx, char* out, size_t out_size) {
  int used = snprintf(out, out_size, "Code: %s", error_problem_name(ctx->problem));
  if (used < 0 || (size_t)used >= out_size) {
    return;
  }
  char* tail = out + used;
  size_t room = out_size - (size_t)used;

  if (ctx->problem == PROBLEM_HA_TLS_REJECTED && ctx->tls_error != 0) {
    snprintf(tail, room, ", TLS -0x%04X", (unsigned)(-ctx->tls_error));
    return;
  }
  // No request was made, or it succeeded: there is no code to show.
  if (ctx->problem == PROBLEM_WIFI_FAILED ||
      ctx->problem == PROBLEM_HA_NAME_NOT_FOUND ||
      ctx->problem == PROBLEM_AWAITING_SETUP) {
    return;
  }
  if (ctx->http_code < 0) {
    snprintf(tail, room, ", HTTP client %d", ctx->http_code);
    return;
  }
  if (ctx->http_code > 0) {
    int status_len = snprintf(tail, room, ", HTTP %d", ctx->http_code);
    if (status_len < 0 || (size_t)status_len >= room) {
      return;
    }
    // Reply text goes in parentheses, cut so the closing one always fits.
    size_t reply_room = room - (size_t)status_len;
    if (reply_room > 4) {
      char reply[ERROR_SCREEN_LINE_CHARS + 1];
      size_t reply_size = reply_room - 3;  // " (" + ")"
      if (reply_size > sizeof(reply)) reply_size = sizeof(reply);
      error_screen_sanitise(ctx->reply_text, reply, reply_size);
      if (reply[0] != '\0') {
        snprintf(tail + status_len, reply_room, " (%s)", reply);
      }
    }
  }
}

/**
 * Compose the whole screen for a problem.
 *
 * Fixed sentences must stay under ERROR_SCREEN_LINE_CHARS; longer ones would
 * be cut silently, so test_error_screen checks every line of every problem.
 * Only the variable parts (address, network name) may legitimately be cut.
 */
inline void error_screen_build(const ErrorContext* ctx, ErrorScreen* out) {
  // Sanitised copies for drawing. The QR payload below uses the raw values:
  // it is scanned, not drawn as text, and must carry the exact names.
  char ssid[33], ip[40], url[128], ap[33];
  error_screen_sanitise(ctx->wifi_ssid ? ctx->wifi_ssid : "?", ssid, sizeof(ssid));
  error_screen_sanitise(ctx->device_ip ? ctx->device_ip : "?", ip, sizeof(ip));
  error_screen_sanitise(ctx->ha_url ? ctx->ha_url : "(none)", url, sizeof(url));
  error_screen_sanitise(ctx->setup_ap_name ? ctx->setup_ap_name : "?", ap, sizeof(ap));
  const ErrorLayer layer = error_layer(ctx->problem);
  const size_t len = ERROR_SCREEN_LINE_CHARS + 1;

  memset(out, 0, sizeof(*out));

  // --- Title and status rows ---

  const char* wifi_state = "FAILED";
  const char* ha_state = "not reached";
  const char* integration_state = "not reached";
  switch (layer) {
    case LAYER_NETWORK:
      snprintf(out->title, len, "Problem: WiFi network");
      break;
    case LAYER_HOME_ASSISTANT:
      snprintf(out->title, len, "Problem: Home Assistant connection");
      wifi_state = "OK";
      ha_state = "FAILED";
      break;
    default:
      snprintf(out->title, len, "Problem: E-Ink Calendar integration");
      wifi_state = "OK";
      ha_state = "OK";
      integration_state =
          ctx->problem == PROBLEM_AWAITING_SETUP ? "WAITING FOR SETUP" : "FAILED";
      break;
  }
  if (layer == LAYER_NETWORK) {
    snprintf(out->status[0], len, "WiFi:            %s", wifi_state);
  } else {
    // The network name is capped so a long one can never push the IP off
    // the line — the IP is what the user types if the QR scan fails.
    snprintf(out->status[0], len, "WiFi:            %s (%.24s, IP %s)", wifi_state, ssid, ip);
  }
  snprintf(out->status[1], len, "Home Assistant:  %s", ha_state);
  snprintf(out->status[2], len, "Integration:     %s", integration_state);

  // --- Cause and recovery ---

  switch (ctx->problem) {
    case PROBLEM_WIFI_FAILED:
      error_screen_add_line(out, "Could not join the WiFi network %s.", ssid);
      error_screen_add_line(out, "Check that the network is up and in range.");
      error_screen_add_line(out, "To change the WiFi settings, join the setup network");
      error_screen_add_line(out, "with the QR code below.");
      break;
    case PROBLEM_HA_NAME_NOT_FOUND:
      error_screen_add_line(out, "The name in the Home Assistant address could not be found (DNS).");
      error_screen_add_line(out, "Check the address for a typo, or that the name still exists.");
      break;
    case PROBLEM_HA_NO_ANSWER:
      error_screen_add_line(out, "Nothing answered at the Home Assistant address");
      error_screen_add_line(out, "(refused or timed out).");
      error_screen_add_line(out, "Check that Home Assistant is running and has not moved.");
      break;
    case PROBLEM_HA_TLS_REJECTED:
      error_screen_add_line(out, "The secure (TLS) connection to Home Assistant failed.");
      error_screen_add_line(out, "This device only supports TLS 1.2. If Home Assistant's SSL");
      error_screen_add_line(out, "profile is Modern (TLS 1.3 only), change it to Intermediate under");
      error_screen_add_line(out, "Settings > System > Network > HTTP server > SSL/TLS.");
      error_screen_add_line(out, "Also check whether the address needs http:// or https://.");
      break;
    case PROBLEM_HA_WRONG_ADDRESS:
      error_screen_add_line(out, "Something answered at this address, but it is not Home Assistant.");
      error_screen_add_line(out, "Use Home Assistant's own address,");
      error_screen_add_line(out, "not a proxy or another service.");
      error_screen_add_line(out, "Check whether it should start with http:// or https://.");
      break;
    case PROBLEM_NOT_INSTALLED:
      error_screen_add_line(out, "Home Assistant has no E-Ink Calendar integration at this address.");
      error_screen_add_line(out, "Install the integration in Home Assistant, then restart it.");
      error_screen_add_line(out, "If it is installed, check that the address below is the right one.");
      error_screen_add_line(out, "To change it, power up, then hold the BOOT button within 3 seconds.");
      break;
    case PROBLEM_AWAITING_SETUP:
      error_screen_add_line(out, "Home Assistant has found this device but it is not set up yet.");
      error_screen_add_line(out, "In Home Assistant, open Settings > Devices & services");
      error_screen_add_line(out, "and add the discovered E-Ink Calendar.");
      break;
    case PROBLEM_DEVICE_UNKNOWN:
      error_screen_add_line(out, "Home Assistant does not recognise this device any more.");
      error_screen_add_line(out, "It may have been removed. It will ask to be added again.");
      break;
    case PROBLEM_HA_ERROR:
      error_screen_add_line(out, "Home Assistant accepted the connection but the request failed.");
      error_screen_add_line(out, "It may still be starting, or the integration has a problem.");
      error_screen_add_line(out, "Check the Home Assistant logs for eink_calendar.");
      break;
    case PROBLEM_BAD_REPLY:
      error_screen_add_line(out, "Home Assistant sent a reply this device could not read.");
      error_screen_add_line(out, "Check that the address below is Home Assistant itself,");
      error_screen_add_line(out, "not a proxy.");
      error_screen_add_line(out, "To change it, power up, then hold the BOOT button within 3 seconds.");
      break;
    case PROBLEM_DOWNLOAD_FAILED:
      error_screen_add_line(out, "The check-in worked but downloading");
      error_screen_add_line(out, "the calendar image failed.");
      error_screen_add_line(out, "Check the Home Assistant logs for eink_calendar.");
      break;
    default:
      error_screen_add_line(out, "Unknown problem.");
      break;
  }

  if (layer == LAYER_HOME_ASSISTANT) {
    error_screen_add_line(out, "To change the address, scan the QR code below.");
  }
  if (layer != LAYER_NETWORK) {
    error_screen_add_line(out, "Address: %s", url);
  }

  // --- QR code: only where the fix is on the device ---

  switch (error_recovery_ui(ctx->problem)) {
    case RECOVERY_UI_WIFI_PORTAL:
      snprintf(out->qr_payload, sizeof(out->qr_payload), "WIFI:T:nopass;S:%s;;",
               ctx->setup_ap_name ? ctx->setup_ap_name : "");
      snprintf(out->qr_caption[0], len,
               "Scan to join the setup network %s (open for %u minutes).",
               ap, (unsigned)(ERROR_RECOVERY_UI_WINDOW_S / 60));
      break;
    case RECOVERY_UI_HA_URL_FORM:
      snprintf(out->qr_payload, sizeof(out->qr_payload), "http://%s",
               ctx->device_ip ? ctx->device_ip : "");
      snprintf(out->qr_caption[0], len,
               "Scan to change the Home Assistant address (open for %u minutes).",
               (unsigned)(ERROR_RECOVERY_UI_WINDOW_S / 60));
      break;
    default:
      break;
  }
  if (out->qr_payload[0] != '\0') {
    snprintf(out->qr_caption[1], len,
             "Later: power up, then hold BOOT within 3 seconds to open setup.");
  }

  // --- Code and retry ---

  error_screen_build_code(ctx, out->code, sizeof(out->code));

  // The screen is drawn once and stays up while the retries back off, so
  // state the policy's cap rather than the current step.
  snprintf(out->retry, len,
           "Retrying at least every %u minutes. The calendar returns once fixed.",
           (unsigned)(error_retry_delay(UINT32_MAX) / 60));
}

#endif  // EINK_CALENDAR_ERROR_SCREEN_H
