#ifndef EINK_CALENDAR_ERROR_SCREEN_H
#define EINK_CALENDAR_ERROR_SCREEN_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "error_policy.h"
#include "lang.h"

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
 *
 * Every string exists in each Language (see lang.h). The problem names on
 * the "Code:" line are identifiers, not prose, and are never translated.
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

/** The fixed strings of the screen, in one language. Formats keep their
 *  arguments in the same order in every language. */
struct ErrorText {
  const char* title_network;
  const char* title_home_assistant;
  const char* title_integration;
  const char* state_ok;
  const char* state_failed;
  const char* state_not_reached;
  const char* state_waiting;
  const char* status_wifi;          // %s state
  const char* status_wifi_detail;   // %s state, %.24s network, %s IP
  const char* status_home_assistant;  // %s state
  const char* status_integration;     // %s state
  const char* unknown_problem;
  const char* change_address;
  const char* address;              // %s URL
  const char* caption_wifi;         // %s setup network, %u minutes
  const char* caption_form;         // %u minutes
  const char* caption_later;
  const char* retry;                // %u minutes
};

inline const ErrorText* error_screen_text(Language lang) {
  static const ErrorText en = {
      "Problem: WiFi network",
      "Problem: Home Assistant connection",
      "Problem: E-Ink Calendar integration",
      "OK",
      "FAILED",
      "not reached",
      "WAITING FOR SETUP",
      "WiFi:            %s",
      "WiFi:            %s (%.24s, IP %s)",
      "Home Assistant:  %s",
      "Integration:     %s",
      "Unknown problem.",
      "To change the address, scan the QR code below.",
      "Address: %s",
      "Scan to join the setup network %s (open for %u minutes).",
      "Scan to change the Home Assistant address (open for %u minutes).",
      "Later: power up, then hold BOOT within 3 seconds to open setup.",
      "Retrying at least every %u minutes. The calendar returns once fixed.",
  };
  static const ErrorText fr = {
      "Probleme: reseau WiFi",
      "Probleme: connexion Home Assistant",
      "Probleme: integration du calendrier",
      "OK",
      "ECHEC",
      "non atteint",
      "EN ATTENTE DE CONFIGURATION",
      "WiFi:            %s",
      "WiFi:            %s (%.24s, IP %s)",
      "Home Assistant:  %s",
      "Integration:     %s",
      "Probleme inconnu.",
      "Pour changer l'adresse, scannez le code QR ci-dessous.",
      "Adresse: %s",
      "Scannez pour rejoindre le reseau %s (ouvert %u minutes).",
      "Scannez pour changer l'adresse de Home Assistant (ouvert %u min).",
      "Plus tard, pour rouvrir: rebranchez, puis tenez BOOT dans les 3 s.",
      "Nouvel essai au moins toutes les %u minutes. Le calendrier reviendra.",
  };
  return lang == LANG_FR ? &fr : &en;
}

/**
 * Cause and recovery lines for a problem: a NULL-terminated list. A line may
 * contain one %s, which receives the WiFi network name.
 */
inline const char* const* error_screen_problem_lines(Language lang, Problem problem) {
#define ERROR_LINES(name, ...) static const char* const name[] = {__VA_ARGS__, NULL}

  ERROR_LINES(en_wifi,
      "Could not join the WiFi network %s.",
      "Check that the network is up and in range.",
      "To change the WiFi settings, join the setup network",
      "with the QR code below.");
  ERROR_LINES(fr_wifi,
      "Connexion impossible au reseau WiFi %s.",
      "Verifiez que le reseau fonctionne et qu'il est a portee.",
      "Pour changer les reglages WiFi, rejoignez le reseau de configuration",
      "avec le code QR ci-dessous.");

  ERROR_LINES(en_name,
      "The name in the Home Assistant address could not be found (DNS).",
      "Check the address for a typo, or that the name still exists.");
  ERROR_LINES(fr_name,
      "Le nom dans l'adresse de Home Assistant est introuvable (DNS).",
      "Verifiez l'adresse (faute de frappe?) ou que le nom existe encore.");

  ERROR_LINES(en_no_answer,
      "Nothing answered at the Home Assistant address",
      "(refused or timed out).",
      "Check that Home Assistant is running and has not moved.");
  ERROR_LINES(fr_no_answer,
      "Rien ne repond a l'adresse de Home Assistant",
      "(connexion refusee ou delai depasse).",
      "Verifiez que Home Assistant fonctionne et n'a pas change d'adresse.");

  ERROR_LINES(en_tls,
      "The secure (TLS) connection to Home Assistant failed.",
      "This device only supports TLS 1.2. If Home Assistant's SSL",
      "profile is Modern (TLS 1.3 only), change it to Intermediate under",
      "Settings > System > Network > HTTP server > SSL/TLS.",
      "Also check whether the address needs http:// or https://.");
  ERROR_LINES(fr_tls,
      "La connexion securisee (TLS) a Home Assistant a echoue.",
      "Cet appareil ne supporte que TLS 1.2. Si le profil SSL de Home",
      "Assistant est Modern (TLS 1.3 seulement), choisissez Intermediate",
      "dans Parametres > Systeme > Reseau > Serveur HTTP > SSL/TLS.",
      "Verifiez aussi si l'adresse doit commencer par http:// ou https://.");

  ERROR_LINES(en_wrong,
      "Something answered at this address, but it is not Home Assistant.",
      "Use Home Assistant's own address,",
      "not a proxy or another service.",
      "Check whether it should start with http:// or https://.");
  ERROR_LINES(fr_wrong,
      "Cette adresse repond, mais ce n'est pas Home Assistant.",
      "Utilisez l'adresse de Home Assistant lui-meme,",
      "pas celle d'un proxy ou d'un autre service.",
      "Verifiez si elle doit commencer par http:// ou https://.");

  ERROR_LINES(en_not_installed,
      "Home Assistant has no E-Ink Calendar integration at this address.",
      "Install the integration in Home Assistant, then restart it.",
      "If it is installed, check that the address below is the right one.",
      "To change it, power up, then hold the BOOT button within 3 seconds.");
  ERROR_LINES(fr_not_installed,
      "Home Assistant n'a pas l'integration E-Ink Calendar a cette adresse.",
      "Installez l'integration dans Home Assistant, puis redemarrez-le.",
      "Si elle est installee, verifiez l'adresse ci-dessous.",
      "Pour la changer: rebranchez, puis tenez BOOT dans les 3 secondes.");

  ERROR_LINES(en_awaiting,
      "Home Assistant has found this device but it is not set up yet.",
      "In Home Assistant, open Settings > Devices & services",
      "and add the discovered E-Ink Calendar.");
  ERROR_LINES(fr_awaiting,
      "Home Assistant a trouve cet appareil, mais il n'est pas configure.",
      "Dans Home Assistant, ouvrez Parametres > Appareils et services",
      "et ajoutez le E-Ink Calendar decouvert.");

  ERROR_LINES(en_unknown_device,
      "Home Assistant does not recognise this device any more.",
      "It may have been removed. It will ask to be added again.");
  ERROR_LINES(fr_unknown_device,
      "Home Assistant ne reconnait plus cet appareil.",
      "Il a peut-etre ete supprime. Il demandera a etre ajoute de nouveau.");

  ERROR_LINES(en_ha_error,
      "Home Assistant accepted the connection but the request failed.",
      "It may still be starting, or the integration has a problem.",
      "Check the Home Assistant logs for eink_calendar.");
  ERROR_LINES(fr_ha_error,
      "Home Assistant a accepte la connexion, mais la requete a echoue.",
      "Il est peut-etre en demarrage, ou l'integration a un probleme.",
      "Consultez les journaux de Home Assistant pour eink_calendar.");

  ERROR_LINES(en_bad_reply,
      "Home Assistant sent a reply this device could not read.",
      "Check that the address below is Home Assistant itself,",
      "not a proxy.",
      "To change it, power up, then hold the BOOT button within 3 seconds.");
  ERROR_LINES(fr_bad_reply,
      "Home Assistant a envoye une reponse illisible pour cet appareil.",
      "Verifiez que l'adresse ci-dessous est bien Home Assistant,",
      "et non un proxy.",
      "Pour la changer: rebranchez, puis tenez BOOT dans les 3 secondes.");

  ERROR_LINES(en_download,
      "The check-in worked but downloading",
      "the calendar image failed.",
      "Check the Home Assistant logs for eink_calendar.");
  ERROR_LINES(fr_download,
      "La connexion a fonctionne, mais le telechargement",
      "de l'image du calendrier a echoue.",
      "Consultez les journaux de Home Assistant pour eink_calendar.");

#undef ERROR_LINES

  const bool fr = lang == LANG_FR;
  switch (problem) {
    case PROBLEM_WIFI_FAILED:       return fr ? fr_wifi : en_wifi;
    case PROBLEM_HA_NAME_NOT_FOUND: return fr ? fr_name : en_name;
    case PROBLEM_HA_NO_ANSWER:      return fr ? fr_no_answer : en_no_answer;
    case PROBLEM_HA_TLS_REJECTED:   return fr ? fr_tls : en_tls;
    case PROBLEM_HA_WRONG_ADDRESS:  return fr ? fr_wrong : en_wrong;
    case PROBLEM_NOT_INSTALLED:     return fr ? fr_not_installed : en_not_installed;
    case PROBLEM_AWAITING_SETUP:    return fr ? fr_awaiting : en_awaiting;
    case PROBLEM_DEVICE_UNKNOWN:    return fr ? fr_unknown_device : en_unknown_device;
    case PROBLEM_HA_ERROR:          return fr ? fr_ha_error : en_ha_error;
    case PROBLEM_BAD_REPLY:         return fr ? fr_bad_reply : en_bad_reply;
    case PROBLEM_DOWNLOAD_FAILED:   return fr ? fr_download : en_download;
    default:                        return NULL;
  }
}

/**
 * Compose the whole screen for a problem.
 *
 * Fixed sentences must stay under ERROR_SCREEN_LINE_CHARS; longer ones would
 * be cut silently, so test_error_screen checks every line of every problem
 * in every language. Only the variable parts (address, network name) may
 * legitimately be cut.
 */
inline void error_screen_build(const ErrorContext* ctx, ErrorScreen* out,
                               Language lang = FIRMWARE_LANGUAGE) {
  // Sanitised copies for drawing. The QR payload below uses the raw values:
  // it is scanned, not drawn as text, and must carry the exact names.
  char ssid[33], ip[40], url[128], ap[33];
  error_screen_sanitise(ctx->wifi_ssid ? ctx->wifi_ssid : "?", ssid, sizeof(ssid));
  error_screen_sanitise(ctx->device_ip ? ctx->device_ip : "?", ip, sizeof(ip));
  error_screen_sanitise(ctx->ha_url ? ctx->ha_url : "(none)", url, sizeof(url));
  error_screen_sanitise(ctx->setup_ap_name ? ctx->setup_ap_name : "?", ap, sizeof(ap));
  const ErrorLayer layer = error_layer(ctx->problem);
  const ErrorText* text = error_screen_text(lang);
  const size_t len = ERROR_SCREEN_LINE_CHARS + 1;
  const unsigned window_minutes = (unsigned)(ERROR_RECOVERY_UI_WINDOW_S / 60);

  memset(out, 0, sizeof(*out));

  // --- Title and status rows ---

  const char* wifi_state = text->state_failed;
  const char* ha_state = text->state_not_reached;
  const char* integration_state = text->state_not_reached;
  switch (layer) {
    case LAYER_NETWORK:
      snprintf(out->title, len, "%s", text->title_network);
      break;
    case LAYER_HOME_ASSISTANT:
      snprintf(out->title, len, "%s", text->title_home_assistant);
      wifi_state = text->state_ok;
      ha_state = text->state_failed;
      break;
    default:
      snprintf(out->title, len, "%s", text->title_integration);
      wifi_state = text->state_ok;
      ha_state = text->state_ok;
      integration_state = ctx->problem == PROBLEM_AWAITING_SETUP
                              ? text->state_waiting
                              : text->state_failed;
      break;
  }
  if (layer == LAYER_NETWORK) {
    snprintf(out->status[0], len, text->status_wifi, wifi_state);
  } else {
    // The network name is capped so a long one can never push the IP off
    // the line — the IP is what the user types if the QR scan fails.
    snprintf(out->status[0], len, text->status_wifi_detail, wifi_state, ssid, ip);
  }
  snprintf(out->status[1], len, text->status_home_assistant, ha_state);
  snprintf(out->status[2], len, text->status_integration, integration_state);

  // --- Cause and recovery ---

  const char* const* lines = error_screen_problem_lines(lang, ctx->problem);
  if (lines) {
    for (; *lines; lines++) {
      error_screen_add_line(out, *lines, ssid);
    }
  } else {
    error_screen_add_line(out, "%s", text->unknown_problem);
  }

  if (layer == LAYER_HOME_ASSISTANT) {
    error_screen_add_line(out, "%s", text->change_address);
  }
  if (layer != LAYER_NETWORK) {
    error_screen_add_line(out, text->address, url);
  }

  // --- QR code: only where the fix is on the device ---

  switch (error_recovery_ui(ctx->problem)) {
    case RECOVERY_UI_WIFI_PORTAL:
      snprintf(out->qr_payload, sizeof(out->qr_payload), "WIFI:T:nopass;S:%s;;",
               ctx->setup_ap_name ? ctx->setup_ap_name : "");
      snprintf(out->qr_caption[0], len, text->caption_wifi, ap, window_minutes);
      break;
    case RECOVERY_UI_HA_URL_FORM:
      snprintf(out->qr_payload, sizeof(out->qr_payload), "http://%s",
               ctx->device_ip ? ctx->device_ip : "");
      snprintf(out->qr_caption[0], len, text->caption_form, window_minutes);
      break;
    default:
      break;
  }
  if (out->qr_payload[0] != '\0') {
    snprintf(out->qr_caption[1], len, "%s", text->caption_later);
  }

  // --- Code and retry ---

  error_screen_build_code(ctx, out->code, sizeof(out->code));

  // The screen is drawn once and stays up while the retries back off, so
  // state the policy's cap rather than the current step.
  snprintf(out->retry, len, text->retry,
           (unsigned)(error_retry_delay(UINT32_MAX) / 60));
}

#endif  // EINK_CALENDAR_ERROR_SCREEN_H
