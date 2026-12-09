#ifndef EINK_CALENDAR_ERROR_POLICY_H
#define EINK_CALENDAR_ERROR_POLICY_H

#include <stdint.h>

/**
 * Error policy — one set of rules for every way a boot can fail.
 *
 * A boot either succeeds or ends with one Problem at one of three layers:
 *
 *   Network          WiFi can't connect
 *   Home Assistant   WiFi is fine, HA can't be reached
 *   Integration      HA answers, but not usefully for this device
 *
 * Every problem is handled the same way:
 *
 *   failure 1     transient — silent, retry in a minute, calendar stays
 *   failure 2+    run the layer's automatic recovery, still silent
 *   failure 5     draw the error screen, once per problem
 *   afterwards    retries back off, never slower than 15 minutes
 *   first success clears everything; the calendar comes back
 *
 * The policy tracks only failures. Bringing the calendar back is the caller's
 * job: whoever draws an error screen must also clear the stored ETag, so the
 * next successful check-in can't be answered "304 Not Modified" and leave the
 * error on the panel.
 *
 * This header is the policy only — no ESP32 dependencies, so it is
 * unit-testable natively (like diagnostics.h). epcal.ino supplies the facts
 * (what failed) and carries out the decisions (sleep, recover, draw).
 */

// Consecutive failures before the error screen replaces the calendar.
#define ERROR_SCREEN_THRESHOLD 5

// Consecutive failures before automatic recovery is attempted. A single
// failure is treated as transient: HA restarting, a WiFi blip.
#define ERROR_RECOVERY_THRESHOLD 2

// While awaiting setup, polls stay quick for this many attempts (about half
// an hour): someone is adding the device in HA and expects the calendar soon.
#define ERROR_SETUP_QUICK_POLLS 30

// How long the manual recovery UI (setup portal, HA address form) stays up
// after its error screen is drawn. The device is awake for all of it.
#define ERROR_RECOVERY_UI_WINDOW_S 600

enum ErrorLayer : uint8_t {
  LAYER_NONE = 0,
  LAYER_NETWORK,
  LAYER_HOME_ASSISTANT,
  LAYER_INTEGRATION,
};

enum Problem : uint8_t {
  PROBLEM_NONE = 0,

  // Network
  PROBLEM_WIFI_FAILED,        // Couldn't join the WiFi network

  // Home Assistant
  PROBLEM_HA_NAME_NOT_FOUND,  // DNS lookup of the HA hostname failed
  PROBLEM_HA_NO_ANSWER,       // Connection refused, or connecting timed out
  PROBLEM_HA_TLS_REJECTED,    // Connected, but the TLS handshake failed
  PROBLEM_HA_WRONG_ADDRESS,   // Something answered that isn't HA (redirect, non-HTTP)

  // Integration
  PROBLEM_NOT_INSTALLED,      // HA has no announce endpoint
  PROBLEM_AWAITING_SETUP,     // HA sees the device; the user hasn't added it yet
  PROBLEM_DEVICE_UNKNOWN,     // HA no longer knows this device (removed)
  PROBLEM_HA_ERROR,           // HA accepted the connection but the request failed
                              // (error status, read timeout, connection lost)
  PROBLEM_BAD_REPLY,          // Success status, unusable body
  PROBLEM_DOWNLOAD_FAILED,    // Check-in worked, bitmap download didn't
};

// Which request failed — the same status means different things per request.
enum RequestKind : uint8_t {
  REQUEST_ANNOUNCE,
  REQUEST_CHECK,
  REQUEST_DOWNLOAD,
};

// What the firmware does by itself, before bothering the user.
enum RecoveryStep : uint8_t {
  RECOVERY_NONE = 0,
  RECOVERY_REDISCOVER,  // Look for HA again via mDNS, then re-announce
  RECOVERY_REANNOUNCE,  // Announce again to the known HA
};

// What the error screen offers the user.
enum RecoveryUi : uint8_t {
  RECOVERY_UI_NONE = 0,     // Nothing on the device: the fix is in HA
  RECOVERY_UI_WIFI_PORTAL,  // Setup access point, to change WiFi
  RECOVERY_UI_HA_URL_FORM,  // Page on the device's IP, to change the HA URL
};

/**
 * Failure state carried across boots.
 *
 * Kept in RTC_NOINIT memory by the caller: unlike RTC_DATA, that survives
 * brownout and watchdog resets as well as deep sleep, so a reset in the
 * middle of drawing an error screen doesn't forget it was attempted. NOINIT
 * memory starts as garbage, hence the magic word — see error_state_validate.
 */
struct ErrorState {
  uint32_t magic;
  uint32_t failures;      // Consecutive failed boots since the last progress
  uint8_t shown_problem;  // Problem whose screen is on the panel, or NONE
  uint8_t furthest_layer; // Latest ErrorLayer failed at since the last success
  uint8_t last_problem;   // Problem of the most recent failed boot
  uint8_t repeats;        // How many boots in a row had last_problem
  uint8_t shown_absent;   // Failed boots in a row whose problem wasn't the shown one
};

// Changes whenever the struct does, so state left by older firmware is reset
#define ERROR_STATE_MAGIC 0xE4C0A705u

// A screen whose problem hasn't occurred for this many failed boots in a row
// is replaced, even if the problems that did occur keep alternating.
#define ERROR_SHOWN_ABSENT_LIMIT 4

// HTTPClient error codes the policy cares about, mirrored here to keep this
// header free of Arduino dependencies.
//   CONNECTION_REFUSED — the only negative code meaning the connection itself
//                        failed (a rejected TLS handshake included)
//   NO_HTTP_SERVER     — connected, but the peer didn't answer in HTTP
#define ERROR_HTTPC_CONNECTION_REFUSED (-1)
#define ERROR_HTTPC_NO_HTTP_SERVER (-7)

inline ErrorLayer error_layer(Problem problem) {
  switch (problem) {
    case PROBLEM_WIFI_FAILED:
      return LAYER_NETWORK;
    case PROBLEM_HA_NAME_NOT_FOUND:
    case PROBLEM_HA_NO_ANSWER:
    case PROBLEM_HA_TLS_REJECTED:
    case PROBLEM_HA_WRONG_ADDRESS:
      return LAYER_HOME_ASSISTANT;
    case PROBLEM_NOT_INSTALLED:
    case PROBLEM_AWAITING_SETUP:
    case PROBLEM_DEVICE_UNKNOWN:
    case PROBLEM_HA_ERROR:
    case PROBLEM_BAD_REPLY:
    case PROBLEM_DOWNLOAD_FAILED:
      return LAYER_INTEGRATION;
    default:
      return LAYER_NONE;
  }
}

/** Stable identifier, for error reports to HA and the error screen. */
inline const char* error_problem_name(Problem problem) {
  switch (problem) {
    case PROBLEM_WIFI_FAILED:       return "wifi_failed";
    case PROBLEM_HA_NAME_NOT_FOUND: return "ha_name_not_found";
    case PROBLEM_HA_NO_ANSWER:      return "ha_no_answer";
    case PROBLEM_HA_TLS_REJECTED:   return "ha_tls_rejected";
    case PROBLEM_HA_WRONG_ADDRESS:  return "ha_wrong_address";
    case PROBLEM_NOT_INSTALLED:     return "not_installed";
    case PROBLEM_AWAITING_SETUP:    return "awaiting_setup";
    case PROBLEM_DEVICE_UNKNOWN:    return "device_unknown";
    case PROBLEM_HA_ERROR:          return "ha_error";
    case PROBLEM_BAD_REPLY:         return "bad_reply";
    case PROBLEM_DOWNLOAD_FAILED:   return "download_failed";
    default:                        return "none";
  }
}

/**
 * Name the problem behind a failed request to Home Assistant.
 *
 * Only for requests that failed. 304 Not Modified is a success and must not
 * be passed in. PROBLEM_AWAITING_SETUP is never returned here either: it is
 * a *successful* announce whose answer is "pending", which the caller
 * reports directly.
 *
 * @param kind        Which request failed
 * @param dns_failed  The HA hostname could not be resolved
 * @param http_code   HTTP status, or HTTPClient's negative error code
 * @param tls_error   mbedTLS handshake error (negative), 0 if none
 */
inline Problem error_classify_request(RequestKind kind, bool dns_failed,
                                      int http_code, int tls_error) {
  if (dns_failed) {
    return PROBLEM_HA_NAME_NOT_FOUND;
  }
  if (http_code == 0 || http_code == ERROR_HTTPC_CONNECTION_REFUSED) {
    // The connection was never established: refused, timed out, or the TLS
    // handshake on top of it failed.
    return tls_error != 0 ? PROBLEM_HA_TLS_REJECTED : PROBLEM_HA_NO_ANSWER;
  }
  if (http_code == ERROR_HTTPC_NO_HTTP_SERVER) {
    // Something accepted the connection but didn't speak HTTP: a wrong port
    // or another service at that address.
    return PROBLEM_HA_WRONG_ADDRESS;
  }
  if (http_code < 0) {
    // Any other HTTPClient error (read timeout, connection lost, ...) comes
    // after HA accepted the connection — usually HA being slow to render.
    // The address is right, so this is not a Home Assistant-layer problem.
    return PROBLEM_HA_ERROR;
  }

  // From here something answered over HTTP.
  if (http_code >= 300 && http_code < 400 && http_code != 304) {
    // The firmware doesn't follow redirects, and HA's API never redirects:
    // the address points at a proxy or some other server. (304 is excluded:
    // HA does send it, as a success, so it can't indicate a wrong address.)
    return PROBLEM_HA_WRONG_ADDRESS;
  }
  if (http_code >= 200 && http_code < 300) {
    return kind == REQUEST_DOWNLOAD ? PROBLEM_DOWNLOAD_FAILED : PROBLEM_BAD_REPLY;
  }
  if (kind == REQUEST_ANNOUNCE) {
    return http_code == 404 ? PROBLEM_NOT_INSTALLED : PROBLEM_HA_ERROR;
  }
  if (http_code == 404 || http_code == 403) {
    // Unknown entry id, or a MAC that doesn't match it.
    return PROBLEM_DEVICE_UNKNOWN;
  }
  return PROBLEM_HA_ERROR;
}

/**
 * Make the state usable at the start of a boot.
 *
 * Resets it on power-on — reconnecting power is the user's "try again now" —
 * and whenever the memory doesn't carry the magic word. Any other reset
 * (deep-sleep wake, brownout, watchdog, panic) keeps it.
 */
inline void error_state_validate(ErrorState* state, bool power_on_reset) {
  if (power_on_reset || state->magic != ERROR_STATE_MAGIC) {
    state->magic = ERROR_STATE_MAGIC;
    state->failures = 0;
    state->shown_problem = PROBLEM_NONE;
    state->furthest_layer = LAYER_NONE;
    state->last_problem = PROBLEM_NONE;
    state->repeats = 0;
    state->shown_absent = 0;
  }
}

/**
 * Count a failed boot.
 *
 * The layers are reached in order — network, Home Assistant, integration —
 * so failing at a later layer than last time means the earlier one works
 * again. That is a success for the earlier problem: the count restarts, and
 * the new problem gets its own silent retries before its screen. (After a
 * power cut the router is often back before Home Assistant is.)
 *
 * Only the *first* time a layer is reached counts as progress — the test is
 * against the furthest layer failed at since the last success. Otherwise a
 * marginal network alternating with a later problem would restart the count
 * on every other boot: no back-off, no screen, no recovery, forever.
 *
 * Failing earlier, failing again where it already failed, a different
 * problem in the same layer, or a local fault (PROBLEM_NONE) keeps counting.
 *
 * shown_problem is left alone: it records what is on the panel, which only
 * a redraw changes.
 */
inline void error_state_record_failure(ErrorState* state, Problem problem) {
  const ErrorLayer layer = error_layer(problem);
  if (layer != LAYER_NONE && layer > state->furthest_layer) {
    if (state->furthest_layer != LAYER_NONE) {
      state->failures = 0;
    }
    state->furthest_layer = (uint8_t)layer;
  }
  state->failures++;

  // A local fault says nothing about which named problem is current, so it
  // neither breaks a streak nor counts against the screen on the panel.
  if (problem == PROBLEM_NONE) {
    return;
  }
  if (state->last_problem == (uint8_t)problem) {
    if (state->repeats < UINT8_MAX) state->repeats++;
  } else {
    state->last_problem = (uint8_t)problem;
    state->repeats = 1;
  }
  if (state->shown_problem == (uint8_t)problem) {
    state->shown_absent = 0;
  } else if (state->shown_absent < UINT8_MAX) {
    state->shown_absent++;
  }
}

inline void error_state_record_success(ErrorState* state) {
  state->failures = 0;
  state->shown_problem = PROBLEM_NONE;
  state->furthest_layer = LAYER_NONE;
  state->last_problem = PROBLEM_NONE;
  state->repeats = 0;
  state->shown_absent = 0;
}

/** Record that this problem's screen is (about to be) on the panel. */
inline void error_state_mark_shown(ErrorState* state, Problem problem) {
  state->shown_problem = problem;
  state->shown_absent = 0;
}

/**
 * Seconds to sleep after the Nth consecutive failure.
 *
 * Quick retries until the screen is shown, so a restarting HA or a WiFi blip
 * is over within minutes; then slower, because each retry costs a WiFi
 * connect; capped at 15 minutes so recovery is never far behind the fix.
 *
 * Awaiting setup is the exception: there the user is acting in HA right now,
 * so polls stay at a minute for ERROR_SETUP_QUICK_POLLS attempts before
 * joining the normal back-off (a device nobody comes back to must not poll
 * every minute forever).
 */
inline uint32_t error_retry_delay(uint32_t failures, Problem problem = PROBLEM_NONE) {
  if (problem == PROBLEM_AWAITING_SETUP && failures < ERROR_SETUP_QUICK_POLLS) {
    return 60;
  }
  if (failures < ERROR_SCREEN_THRESHOLD) return 60;
  if (failures < ERROR_SCREEN_THRESHOLD + 3) return 300;
  return 900;
}

/** What the firmware should try by itself on this boot. */
inline RecoveryStep error_recovery_step(const ErrorState* state, Problem problem) {
  if (state->failures < ERROR_RECOVERY_THRESHOLD) {
    return RECOVERY_NONE;
  }
  if (error_layer(problem) == LAYER_HOME_ASSISTANT) {
    // HA may have moved; the stored address is all we'd otherwise ever try.
    return RECOVERY_REDISCOVER;
  }
  if (problem == PROBLEM_DEVICE_UNKNOWN || problem == PROBLEM_NOT_INSTALLED) {
    // Stored entry id / endpoints are stale: ask HA for the current ones.
    return RECOVERY_REANNOUNCE;
  }
  return RECOVERY_NONE;
}

/**
 * Whether to draw this problem's error screen now. Never when it is already
 * the one showing. Otherwise:
 *
 *  - With the calendar on the panel, only past the threshold: a failure
 *    stays silent until it has lasted.
 *  - With an error screen for an *earlier* layer on the panel, at once. The
 *    calendar is already gone, so waiting protects nothing, and the panel
 *    would claim e.g. "WiFi FAILED" while WiFi works and Home Assistant is
 *    what fails.
 *  - With an error screen for the *same* layer on the panel, once the new
 *    problem has been seen twice in a row. One odd result is usually noise
 *    (a lookup failing once while HA is down), and two problems alternating
 *    would otherwise redraw the panel on every boot. Two exceptions: during
 *    setup it is replaced at once (someone is acting, the changes are real:
 *    "not installed" becomes "waiting for setup"); and a screen whose own
 *    problem hasn't occurred for ERROR_SHOWN_ABSENT_LIMIT failed boots is
 *    replaced even if the others never repeat.
 *  - With an error screen for a *later* layer on the panel (things got
 *    worse), past the normal threshold again, even during setup — so a
 *    flapping network can't redraw the panel on every boot.
 *
 * @param setting_up  The device has never been fully configured. Someone is
 *                    standing at it, so the screen appears at the first
 *                    failure instead of after ERROR_SCREEN_THRESHOLD.
 */
inline bool error_should_draw_screen(const ErrorState* state, Problem problem,
                                     bool setting_up = false) {
  if (problem == PROBLEM_NONE || state->shown_problem == problem) {
    return false;
  }
  const Problem shown = (Problem)state->shown_problem;
  if (shown != PROBLEM_NONE) {
    const ErrorLayer layer = error_layer(problem);
    const ErrorLayer shown_layer = error_layer(shown);
    if (layer > shown_layer) return true;
    if (layer == shown_layer) {
      return setting_up ||
             (state->last_problem == (uint8_t)problem && state->repeats >= 2) ||
             state->shown_absent >= ERROR_SHOWN_ABSENT_LIMIT;
    }
    return state->failures >= ERROR_SCREEN_THRESHOLD;
  }
  const uint32_t threshold = setting_up ? 1 : ERROR_SCREEN_THRESHOLD;
  return state->failures >= threshold;
}

/** What the user can do on the device itself about this problem. */
inline RecoveryUi error_recovery_ui(Problem problem) {
  switch (error_layer(problem)) {
    case LAYER_NETWORK:        return RECOVERY_UI_WIFI_PORTAL;
    case LAYER_HOME_ASSISTANT: return RECOVERY_UI_HA_URL_FORM;
    default:                   return RECOVERY_UI_NONE;
  }
}

#endif  // EINK_CALENDAR_ERROR_POLICY_H
