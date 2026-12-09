/**
 * Native unit tests for the firmware's error policy (error_policy.h).
 *
 * One policy covers every way a boot can fail, at three layers — network,
 * Home Assistant, and the integration running on it:
 *
 *   - a single failure is transient (silent, quick retry),
 *   - repeated failures first trigger automatic recovery, then an error
 *     screen drawn once per problem,
 *   - retries back off, but never slower than 15 minutes,
 *   - the first success clears everything.
 *
 * Run with: pio test -e native
 */
#include <unity.h>
#include <string.h>

#include "error_policy.h"

void setUp(void) {}
void tearDown(void) {}

static const int TLS_EOF = -29312;  // mbedTLS -0x7280, what a TLS 1.3-only HA answers
static const bool DNS_OK = false;
static const bool DNS_FAILED = true;

static ErrorState fresh_state(void) {
    ErrorState state;
    memset(&state, 0xA5, sizeof(state));  // uninitialised RTC memory
    error_state_validate(&state, true);
    return state;
}

static ErrorState state_after_failures(uint32_t count, Problem problem) {
    ErrorState state = fresh_state();
    for (uint32_t i = 0; i < count; i++) {
        error_state_record_failure(&state, problem);
    }
    return state;
}

// --- Classification: Home Assistant layer ---

void test_failed_dns_lookup_is_name_not_found(void) {
    // Takes precedence: nothing else was even attempted.
    TEST_ASSERT_EQUAL(PROBLEM_HA_NAME_NOT_FOUND,
                      error_classify_request(REQUEST_CHECK, DNS_FAILED, -1, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_NAME_NOT_FOUND,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_FAILED, -1, 0));
}

void test_failed_connection_without_tls_error_is_no_answer(void) {
    // HTTPClient -1: the connection itself was refused or timed out.
    TEST_ASSERT_EQUAL(PROBLEM_HA_NO_ANSWER,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -1, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_NO_ANSWER,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, -1, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_NO_ANSWER,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 0, 0));
}

void test_failure_after_connecting_is_not_an_address_problem(void) {
    // HA accepted the connection, then the exchange failed — typically a
    // read timeout while HA is slow to render. Offering to change the HA
    // address would be the wrong advice.
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -11, 0));  // read timeout
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -5, 0));   // connection lost
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, -11, 0));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_HA_ERROR));
}

void test_tls_error_only_counts_when_the_connection_failed(void) {
    // The TLS error is only meaningful for a failed connect (-1 or 0). After
    // a successful handshake a leftover value must not be blamed.
    TEST_ASSERT_EQUAL(PROBLEM_HA_TLS_REJECTED,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 0, TLS_EOF));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -11, TLS_EOF));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -5, TLS_EOF));
}

void test_non_http_reply_means_the_address_is_not_home_assistant(void) {
    // HTTPClient -7: something accepted the connection but didn't speak HTTP
    // — a wrong port or another service.
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -7, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, -7, 0));
}

void test_redirect_range_boundaries(void) {
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 300, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 399, 0));
    TEST_ASSERT_EQUAL(PROBLEM_BAD_REPLY,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 299, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 400, 0));
}

void test_not_modified_is_never_a_wrong_address(void) {
    // 304 is a success (calendar unchanged) and callers don't classify it.
    // If one ever does, it must not send the user to the address form.
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 304, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 304, 0));
}

void test_redirect_means_the_address_is_not_home_assistant(void) {
    // e.g. an http:// URL answered by a proxy redirecting to https.
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 301, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 302, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_WRONG_ADDRESS,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 308, 0));
}

void test_tls_handshake_error_is_tls_rejected(void) {
    TEST_ASSERT_EQUAL(PROBLEM_HA_TLS_REJECTED,
                      error_classify_request(REQUEST_CHECK, DNS_OK, -1, TLS_EOF));
    TEST_ASSERT_EQUAL(PROBLEM_HA_TLS_REJECTED,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, -1, TLS_EOF));
}

// --- Classification: integration layer ---

void test_announce_404_means_integration_not_installed(void) {
    TEST_ASSERT_EQUAL(PROBLEM_NOT_INSTALLED,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 404, 0));
}

void test_check_404_or_403_means_device_unknown(void) {
    // The integration answers 404 for an entry it doesn't have and 403 for a
    // MAC that doesn't match: either way HA no longer knows this device.
    TEST_ASSERT_EQUAL(PROBLEM_DEVICE_UNKNOWN,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 404, 0));
    TEST_ASSERT_EQUAL(PROBLEM_DEVICE_UNKNOWN,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 403, 0));
    TEST_ASSERT_EQUAL(PROBLEM_DEVICE_UNKNOWN,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 404, 0));
    TEST_ASSERT_EQUAL(PROBLEM_DEVICE_UNKNOWN,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 403, 0));
}

void test_other_error_statuses_are_ha_error(void) {
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 503, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 500, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 500, 0));
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 403, 0));
}

void test_success_status_that_still_failed_is_bad_reply(void) {
    // e.g. HTTP 200 whose body isn't our JSON — a proxy's login page.
    TEST_ASSERT_EQUAL(PROBLEM_BAD_REPLY,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 200, 0));
    TEST_ASSERT_EQUAL(PROBLEM_BAD_REPLY,
                      error_classify_request(REQUEST_ANNOUNCE, DNS_OK, 200, 0));
}

void test_failed_download_with_success_status_is_download_failed(void) {
    // Truncated or wrong-sized bitmap chunk.
    TEST_ASSERT_EQUAL(PROBLEM_DOWNLOAD_FAILED,
                      error_classify_request(REQUEST_DOWNLOAD, DNS_OK, 200, 0));
}

void test_http_status_wins_over_stale_tls_error(void) {
    // A status means connect and TLS both worked.
    TEST_ASSERT_EQUAL(PROBLEM_HA_ERROR,
                      error_classify_request(REQUEST_CHECK, DNS_OK, 503, TLS_EOF));
}

// --- Layers ---

void test_every_problem_belongs_to_one_layer(void) {
    TEST_ASSERT_EQUAL(LAYER_NONE, error_layer(PROBLEM_NONE));
    TEST_ASSERT_EQUAL(LAYER_NETWORK, error_layer(PROBLEM_WIFI_FAILED));
    TEST_ASSERT_EQUAL(LAYER_HOME_ASSISTANT, error_layer(PROBLEM_HA_NAME_NOT_FOUND));
    TEST_ASSERT_EQUAL(LAYER_HOME_ASSISTANT, error_layer(PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL(LAYER_HOME_ASSISTANT, error_layer(PROBLEM_HA_TLS_REJECTED));
    TEST_ASSERT_EQUAL(LAYER_HOME_ASSISTANT, error_layer(PROBLEM_HA_WRONG_ADDRESS));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_NOT_INSTALLED));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_DEVICE_UNKNOWN));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_HA_ERROR));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_BAD_REPLY));
    TEST_ASSERT_EQUAL(LAYER_INTEGRATION, error_layer(PROBLEM_DOWNLOAD_FAILED));
}

void test_problem_names_are_stable(void) {
    // Sent to HA in error reports and printed on the error screen.
    TEST_ASSERT_EQUAL_STRING("wifi_failed", error_problem_name(PROBLEM_WIFI_FAILED));
    TEST_ASSERT_EQUAL_STRING("ha_name_not_found", error_problem_name(PROBLEM_HA_NAME_NOT_FOUND));
    TEST_ASSERT_EQUAL_STRING("ha_no_answer", error_problem_name(PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL_STRING("ha_tls_rejected", error_problem_name(PROBLEM_HA_TLS_REJECTED));
    TEST_ASSERT_EQUAL_STRING("ha_wrong_address", error_problem_name(PROBLEM_HA_WRONG_ADDRESS));
    TEST_ASSERT_EQUAL_STRING("awaiting_setup", error_problem_name(PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL_STRING("not_installed", error_problem_name(PROBLEM_NOT_INSTALLED));
    TEST_ASSERT_EQUAL_STRING("device_unknown", error_problem_name(PROBLEM_DEVICE_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("ha_error", error_problem_name(PROBLEM_HA_ERROR));
    TEST_ASSERT_EQUAL_STRING("bad_reply", error_problem_name(PROBLEM_BAD_REPLY));
    TEST_ASSERT_EQUAL_STRING("download_failed", error_problem_name(PROBLEM_DOWNLOAD_FAILED));
    TEST_ASSERT_EQUAL_STRING("none", error_problem_name(PROBLEM_NONE));
}

// --- State across resets ---

void test_power_on_starts_clean(void) {
    ErrorState state = fresh_state();
    TEST_ASSERT_EQUAL_UINT32(0, state.failures);
    TEST_ASSERT_EQUAL(PROBLEM_NONE, state.shown_problem);
}

void test_garbage_memory_without_power_on_starts_clean(void) {
    ErrorState state;
    memset(&state, 0xA5, sizeof(state));
    error_state_validate(&state, false);
    TEST_ASSERT_EQUAL_UINT32(0, state.failures);
    TEST_ASSERT_EQUAL(PROBLEM_NONE, state.shown_problem);
}

void test_state_survives_resets_that_are_not_power_on(void) {
    // Deep-sleep wake, but also a brownout or watchdog reset in the middle of
    // drawing the error screen: forgetting the state there would restart the
    // fast retries on exactly the tired battery that caused the reset.
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_validate(&state, false);

    TEST_ASSERT_EQUAL_UINT32(6, state.failures);
    TEST_ASSERT_EQUAL(PROBLEM_HA_NO_ANSWER, state.shown_problem);
}

void test_power_on_clears_an_ongoing_outage(void) {
    // Reconnecting power is the user's "try again now".
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_validate(&state, true);
    TEST_ASSERT_EQUAL_UINT32(0, state.failures);
}

void test_success_clears_everything(void) {
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_success(&state);

    TEST_ASSERT_EQUAL_UINT32(0, state.failures);
    TEST_ASSERT_EQUAL(PROBLEM_NONE, state.shown_problem);
}

// --- Retry back-off ---

void test_retries_are_quick_until_the_screen_is_shown(void) {
    for (uint32_t failures = 1; failures < ERROR_SCREEN_THRESHOLD; failures++) {
        TEST_ASSERT_EQUAL_UINT32(60, error_retry_delay(failures));
    }
}

void test_retries_slow_down_after_the_screen(void) {
    TEST_ASSERT_EQUAL_UINT32(300, error_retry_delay(ERROR_SCREEN_THRESHOLD));
    TEST_ASSERT_EQUAL_UINT32(300, error_retry_delay(ERROR_SCREEN_THRESHOLD + 2));
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(ERROR_SCREEN_THRESHOLD + 3));
}

void test_retries_never_slower_than_fifteen_minutes(void) {
    uint32_t previous = 0;
    for (uint32_t failures = 0; failures <= 500; failures++) {
        uint32_t delay = error_retry_delay(failures);
        TEST_ASSERT_TRUE(delay >= 60);
        TEST_ASSERT_TRUE(delay <= 900);
        TEST_ASSERT_TRUE(delay >= previous);
        previous = delay;
    }
}

// --- Automatic recovery ---

void test_single_failure_is_transient(void) {
    // No recovery step, no screen: just try again in a minute.
    ErrorState state = state_after_failures(1, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_DEVICE_UNKNOWN));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_NOT_INSTALLED));
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_home_assistant_problems_trigger_rediscovery_from_second_failure(void) {
    // HA may have moved: look for it again on the network.
    ErrorState state = state_after_failures(2, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_NAME_NOT_FOUND));
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_TLS_REJECTED));
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_WRONG_ADDRESS));

    state = state_after_failures(40, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_NO_ANSWER));
}

void test_unknown_device_and_missing_integration_trigger_reannounce(void) {
    ErrorState state = state_after_failures(2, PROBLEM_DEVICE_UNKNOWN);
    TEST_ASSERT_EQUAL(RECOVERY_REANNOUNCE, error_recovery_step(&state, PROBLEM_DEVICE_UNKNOWN));
    TEST_ASSERT_EQUAL(RECOVERY_REANNOUNCE, error_recovery_step(&state, PROBLEM_NOT_INSTALLED));
}

void test_problems_only_waiting_can_fix_have_no_recovery_step(void) {
    ErrorState state = state_after_failures(3, PROBLEM_HA_ERROR);
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_HA_ERROR));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_BAD_REPLY));
    // Awaiting setup: the announce that reports it *is* the poll.
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_DOWNLOAD_FAILED));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_WIFI_FAILED));
    TEST_ASSERT_EQUAL(RECOVERY_NONE, error_recovery_step(&state, PROBLEM_NONE));
}

// --- Error screen ---

void test_screen_not_drawn_before_threshold(void) {
    ErrorState state = state_after_failures(ERROR_SCREEN_THRESHOLD - 1, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_screen_drawn_at_fifth_failure(void) {
    TEST_ASSERT_EQUAL_UINT32(5, ERROR_SCREEN_THRESHOLD);
    ErrorState state = state_after_failures(5, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_screen_drawn_once_per_problem(void) {
    // A full refresh is 37 s of high current — never repeat it needlessly.
    ErrorState state = state_after_failures(5, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_screen_redrawn_when_the_problem_changes(void) {
    // Still the Home Assistant layer, but now it answers and rejects TLS:
    // the advice on the panel is wrong, so it is replaced — once the new
    // diagnosis has repeated (see the "twice in a row" tests).
    ErrorState state = state_after_failures(5, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_failure(&state, PROBLEM_HA_TLS_REJECTED);
    error_state_record_failure(&state, PROBLEM_HA_TLS_REJECTED);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_TLS_REJECTED));
}

void test_no_screen_without_a_problem(void) {
    ErrorState state = state_after_failures(9, PROBLEM_NONE);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_NONE));
}

// --- Getting further than before counts as a success for what failed ---

void test_wifi_working_again_restarts_the_count_for_home_assistant(void) {
    // Router and HA both down overnight; the router comes back first. WiFi
    // working is a success for the WiFi problem: Home Assistant now gets its
    // own count and its own quick retries.
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_mark_shown(&state, PROBLEM_WIFI_FAILED);

    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);

    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
    TEST_ASSERT_EQUAL_UINT32(60, error_retry_delay(state.failures, PROBLEM_HA_NO_ANSWER));
}

void test_a_screen_on_the_panel_is_updated_as_soon_as_it_is_out_of_date(void) {
    // The panel says "WiFi FAILED" but WiFi works now and Home Assistant is
    // what fails. The calendar is already gone, so there is nothing to
    // protect by waiting: show the current state at once.
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_mark_shown(&state, PROBLEM_WIFI_FAILED);

    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);

    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_an_updated_screen_is_still_drawn_only_once(void) {
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_mark_shown(&state, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_with_the_calendar_still_up_a_new_layer_waits_for_its_own_threshold(void) {
    // WiFi failed a few times without a screen, then Home Assistant fails:
    // the calendar is still on the panel, so the failure stays silent.
    ErrorState state = state_after_failures(3, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_falling_back_to_an_earlier_layer_waits_before_replacing_the_screen(void) {
    // "Home Assistant FAILED" is showing and now WiFi drops for one boot: a
    // flapping network must not redraw the panel every minute.
    ErrorState state = state_after_failures(1, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_WIFI_FAILED));

    for (int i = 0; i < ERROR_SCREEN_THRESHOLD; i++) {
        error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    }
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_WIFI_FAILED));
}

void test_a_local_fault_never_replaces_a_screen(void) {
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_mark_shown(&state, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_NONE);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_NONE));
}

void test_home_assistant_answering_restarts_the_count_for_the_integration(void) {
    ErrorState state = state_after_failures(9, PROBLEM_HA_TLS_REJECTED);
    error_state_record_failure(&state, PROBLEM_DEVICE_UNKNOWN);
    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
}

void test_wifi_working_restarts_the_count_even_straight_to_the_integration(void) {
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_HA_ERROR);
    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
}

void test_the_new_layer_then_counts_up_to_its_own_screen(void) {
    ErrorState state = state_after_failures(9, PROBLEM_WIFI_FAILED);
    error_state_mark_shown(&state, PROBLEM_WIFI_FAILED);
    for (int i = 0; i < ERROR_SCREEN_THRESHOLD; i++) {
        error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    }
    TEST_ASSERT_EQUAL_UINT32(ERROR_SCREEN_THRESHOLD, state.failures);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
}

void test_getting_less_far_keeps_counting(void) {
    // HA was failing and now WiFi fails too: things got worse, not better.
    ErrorState state = state_after_failures(3, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    TEST_ASSERT_EQUAL_UINT32(4, state.failures);
    // ...and getting back to where it already failed is not progress either
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_EQUAL_UINT32(5, state.failures);
}

void test_flapping_between_two_layers_still_backs_off_and_shows_a_screen(void) {
    // Marginal WiFi while Home Assistant is down: WiFi, HA, WiFi, HA... If
    // every return to the later layer restarted the count, the device would
    // retry every minute forever and never say anything.
    ErrorState state = fresh_state();
    for (int i = 0; i < 10; i++) {
        error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
        error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    }
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(state.failures, PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL(RECOVERY_REDISCOVER, error_recovery_step(&state, PROBLEM_HA_NO_ANSWER));
}

void test_the_count_restarts_at_most_once_per_layer(void) {
    ErrorState state = state_after_failures(6, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);   // progress
    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
    error_state_record_failure(&state, PROBLEM_HA_ERROR);       // progress
    TEST_ASSERT_EQUAL_UINT32(1, state.failures);
    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_HA_ERROR);
    TEST_ASSERT_EQUAL_UINT32(4, state.failures);
}

void test_a_same_layer_change_must_repeat_before_replacing_the_screen(void) {
    // One odd result is usually noise (a lookup failing once while HA is
    // down). Seen twice in a row, the diagnosis has really changed.
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);

    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NAME_NOT_FOUND));

    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_NAME_NOT_FOUND));
}

void test_two_problems_alternating_in_one_layer_never_redraw(void) {
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);
    for (int i = 0; i < 10; i++) {
        error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
        TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NAME_NOT_FOUND));
        error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
        TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_NO_ANSWER));
    }
}

void test_a_screen_whose_problem_is_gone_is_replaced_even_if_others_alternate(void) {
    // "Device unknown" is showing but no longer happens; two other
    // integration problems alternate and never repeat. The advice on the
    // panel is simply wrong, so after a few boots it goes.
    ErrorState state = state_after_failures(6, PROBLEM_DEVICE_UNKNOWN);
    error_state_mark_shown(&state, PROBLEM_DEVICE_UNKNOWN);

    const Problem seq[] = {PROBLEM_HA_ERROR, PROBLEM_DOWNLOAD_FAILED,
                           PROBLEM_HA_ERROR, PROBLEM_DOWNLOAD_FAILED};
    for (int i = 0; i < ERROR_SHOWN_ABSENT_LIMIT; i++) {
        TEST_ASSERT_FALSE(error_should_draw_screen(&state, seq[i]));
        error_state_record_failure(&state, seq[i]);
    }
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_DOWNLOAD_FAILED));

    // ...and the new screen is then stable against the same alternation
    error_state_mark_shown(&state, PROBLEM_DOWNLOAD_FAILED);
    for (int i = 0; i < 10; i++) {
        error_state_record_failure(&state, PROBLEM_HA_ERROR);
        TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_ERROR));
        error_state_record_failure(&state, PROBLEM_DOWNLOAD_FAILED);
        TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_DOWNLOAD_FAILED));
    }
}

void test_a_local_fault_does_not_break_a_repeat(void) {
    ErrorState state = state_after_failures(6, PROBLEM_DEVICE_UNKNOWN);
    error_state_mark_shown(&state, PROBLEM_DEVICE_UNKNOWN);
    error_state_record_failure(&state, PROBLEM_DOWNLOAD_FAILED);
    error_state_record_failure(&state, PROBLEM_NONE);
    error_state_record_failure(&state, PROBLEM_DOWNLOAD_FAILED);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_DOWNLOAD_FAILED));
}

void test_the_repeat_must_be_of_the_problem_asked_about(void) {
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_HA_TLS_REJECTED));
}

void test_success_and_power_on_forget_the_streaks(void) {
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    error_state_record_success(&state);
    TEST_ASSERT_EQUAL(PROBLEM_NONE, state.last_problem);
    TEST_ASSERT_EQUAL_UINT8(0, state.repeats);
    TEST_ASSERT_EQUAL_UINT8(0, state.shown_absent);

    error_state_record_failure(&state, PROBLEM_HA_NAME_NOT_FOUND);
    error_state_validate(&state, true);
    TEST_ASSERT_EQUAL(PROBLEM_NONE, state.last_problem);
    TEST_ASSERT_EQUAL_UINT8(0, state.repeats);
    TEST_ASSERT_EQUAL_UINT8(0, state.shown_absent);
}

void test_a_later_layer_still_replaces_the_screen_at_once(void) {
    ErrorState state = state_after_failures(6, PROBLEM_HA_NO_ANSWER);
    error_state_mark_shown(&state, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_HA_ERROR);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_HA_ERROR));
}

void test_falling_back_waits_for_the_threshold_even_during_setup(void) {
    // "Waiting for setup" is showing and WiFi misses one boot: don't swap
    // screens and open the setup network for a blip.
    ErrorState state = state_after_failures(1, PROBLEM_AWAITING_SETUP);
    error_state_mark_shown(&state, PROBLEM_AWAITING_SETUP);
    for (int i = 0; i < ERROR_SCREEN_THRESHOLD - 2; i++) {
        error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    }
    TEST_ASSERT_EQUAL_UINT32(ERROR_SCREEN_THRESHOLD - 1, state.failures);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_WIFI_FAILED, true));
    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_WIFI_FAILED, true));
}

void test_a_different_problem_in_the_same_layer_keeps_counting(void) {
    ErrorState state = state_after_failures(3, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_HA_TLS_REJECTED);
    TEST_ASSERT_EQUAL_UINT32(4, state.failures);
}

void test_a_local_fault_keeps_counting(void) {
    ErrorState state = state_after_failures(3, PROBLEM_HA_NO_ANSWER);
    error_state_record_failure(&state, PROBLEM_NONE);
    TEST_ASSERT_EQUAL_UINT32(4, state.failures);
    error_state_record_failure(&state, PROBLEM_HA_NO_ANSWER);
    TEST_ASSERT_EQUAL_UINT32(5, state.failures);
}

void test_success_forgets_the_failing_layer(void) {
    ErrorState state = state_after_failures(3, PROBLEM_DEVICE_UNKNOWN);
    error_state_record_success(&state);
    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    error_state_record_failure(&state, PROBLEM_WIFI_FAILED);
    TEST_ASSERT_EQUAL_UINT32(2, state.failures);
}

// --- First-time setup: someone is standing at the device ---

void test_during_setup_the_screen_is_drawn_at_the_first_failure(void) {
    // "Add this device in Home Assistant" must not wait five minutes.
    ErrorState state = state_after_failures(1, PROBLEM_AWAITING_SETUP);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_AWAITING_SETUP, true));
}

void test_during_setup_the_screen_is_still_drawn_once_per_problem(void) {
    ErrorState state = state_after_failures(1, PROBLEM_AWAITING_SETUP);
    error_state_mark_shown(&state, PROBLEM_AWAITING_SETUP);
    error_state_record_failure(&state, PROBLEM_AWAITING_SETUP);
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_AWAITING_SETUP, true));
    // During setup a change in the same layer is real, and shown at once
    error_state_record_failure(&state, PROBLEM_NOT_INSTALLED);
    TEST_ASSERT_TRUE(error_should_draw_screen(&state, PROBLEM_NOT_INSTALLED, true));
    TEST_ASSERT_FALSE(error_should_draw_screen(&state, PROBLEM_NOT_INSTALLED, false));
}

void test_awaiting_setup_keeps_polling_quickly_for_a_while(void) {
    // The user adds the device in HA and expects the calendar soon after,
    // not up to 15 minutes later.
    TEST_ASSERT_EQUAL_UINT32(60, error_retry_delay(1, PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL_UINT32(60, error_retry_delay(ERROR_SCREEN_THRESHOLD + 5,
                                                   PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL_UINT32(60, error_retry_delay(ERROR_SETUP_QUICK_POLLS - 1,
                                                   PROBLEM_AWAITING_SETUP));
}

void test_awaiting_setup_backs_off_if_nobody_comes(void) {
    // A device left unconfigured for days must not poll every minute forever.
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(ERROR_SETUP_QUICK_POLLS,
                                                    PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(1000, PROBLEM_AWAITING_SETUP));
}

void test_other_problems_use_the_standard_backoff(void) {
    TEST_ASSERT_EQUAL_UINT32(300, error_retry_delay(ERROR_SCREEN_THRESHOLD,
                                                    PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(ERROR_SCREEN_THRESHOLD + 3,
                                                    PROBLEM_NOT_INSTALLED));
}

// --- Manual recovery offered on the screen ---

void test_network_problem_offers_the_wifi_setup_portal(void) {
    TEST_ASSERT_EQUAL(RECOVERY_UI_WIFI_PORTAL, error_recovery_ui(PROBLEM_WIFI_FAILED));
}

void test_home_assistant_problems_offer_the_address_form(void) {
    // QR code to the device's own page, where the HA URL can be changed.
    TEST_ASSERT_EQUAL(RECOVERY_UI_HA_URL_FORM, error_recovery_ui(PROBLEM_HA_NAME_NOT_FOUND));
    TEST_ASSERT_EQUAL(RECOVERY_UI_HA_URL_FORM, error_recovery_ui(PROBLEM_HA_NO_ANSWER));
    TEST_ASSERT_EQUAL(RECOVERY_UI_HA_URL_FORM, error_recovery_ui(PROBLEM_HA_TLS_REJECTED));
    TEST_ASSERT_EQUAL(RECOVERY_UI_HA_URL_FORM, error_recovery_ui(PROBLEM_HA_WRONG_ADDRESS));
}

void test_integration_problems_are_fixed_in_home_assistant(void) {
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_NOT_INSTALLED));
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_DEVICE_UNKNOWN));
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_HA_ERROR));
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_BAD_REPLY));
    TEST_ASSERT_EQUAL(RECOVERY_UI_NONE, error_recovery_ui(PROBLEM_DOWNLOAD_FAILED));
}

void test_recovery_ui_stays_open_ten_minutes(void) {
    TEST_ASSERT_EQUAL_UINT32(600, ERROR_RECOVERY_UI_WINDOW_S);
}

int main(int argc, char** argv) {
    UNITY_BEGIN();
    RUN_TEST(test_failed_dns_lookup_is_name_not_found);
    RUN_TEST(test_failed_connection_without_tls_error_is_no_answer);
    RUN_TEST(test_failure_after_connecting_is_not_an_address_problem);
    RUN_TEST(test_tls_error_only_counts_when_the_connection_failed);
    RUN_TEST(test_non_http_reply_means_the_address_is_not_home_assistant);
    RUN_TEST(test_redirect_range_boundaries);
    RUN_TEST(test_not_modified_is_never_a_wrong_address);
    RUN_TEST(test_redirect_means_the_address_is_not_home_assistant);
    RUN_TEST(test_tls_handshake_error_is_tls_rejected);
    RUN_TEST(test_announce_404_means_integration_not_installed);
    RUN_TEST(test_check_404_or_403_means_device_unknown);
    RUN_TEST(test_other_error_statuses_are_ha_error);
    RUN_TEST(test_success_status_that_still_failed_is_bad_reply);
    RUN_TEST(test_failed_download_with_success_status_is_download_failed);
    RUN_TEST(test_http_status_wins_over_stale_tls_error);
    RUN_TEST(test_every_problem_belongs_to_one_layer);
    RUN_TEST(test_problem_names_are_stable);
    RUN_TEST(test_power_on_starts_clean);
    RUN_TEST(test_garbage_memory_without_power_on_starts_clean);
    RUN_TEST(test_state_survives_resets_that_are_not_power_on);
    RUN_TEST(test_power_on_clears_an_ongoing_outage);
    RUN_TEST(test_success_clears_everything);
    RUN_TEST(test_retries_are_quick_until_the_screen_is_shown);
    RUN_TEST(test_retries_slow_down_after_the_screen);
    RUN_TEST(test_retries_never_slower_than_fifteen_minutes);
    RUN_TEST(test_single_failure_is_transient);
    RUN_TEST(test_home_assistant_problems_trigger_rediscovery_from_second_failure);
    RUN_TEST(test_unknown_device_and_missing_integration_trigger_reannounce);
    RUN_TEST(test_problems_only_waiting_can_fix_have_no_recovery_step);
    RUN_TEST(test_screen_not_drawn_before_threshold);
    RUN_TEST(test_screen_drawn_at_fifth_failure);
    RUN_TEST(test_screen_drawn_once_per_problem);
    RUN_TEST(test_screen_redrawn_when_the_problem_changes);
    RUN_TEST(test_no_screen_without_a_problem);
    RUN_TEST(test_wifi_working_again_restarts_the_count_for_home_assistant);
    RUN_TEST(test_a_screen_on_the_panel_is_updated_as_soon_as_it_is_out_of_date);
    RUN_TEST(test_an_updated_screen_is_still_drawn_only_once);
    RUN_TEST(test_with_the_calendar_still_up_a_new_layer_waits_for_its_own_threshold);
    RUN_TEST(test_falling_back_to_an_earlier_layer_waits_before_replacing_the_screen);
    RUN_TEST(test_a_local_fault_never_replaces_a_screen);
    RUN_TEST(test_home_assistant_answering_restarts_the_count_for_the_integration);
    RUN_TEST(test_wifi_working_restarts_the_count_even_straight_to_the_integration);
    RUN_TEST(test_the_new_layer_then_counts_up_to_its_own_screen);
    RUN_TEST(test_getting_less_far_keeps_counting);
    RUN_TEST(test_flapping_between_two_layers_still_backs_off_and_shows_a_screen);
    RUN_TEST(test_the_count_restarts_at_most_once_per_layer);
    RUN_TEST(test_a_same_layer_change_must_repeat_before_replacing_the_screen);
    RUN_TEST(test_two_problems_alternating_in_one_layer_never_redraw);
    RUN_TEST(test_a_screen_whose_problem_is_gone_is_replaced_even_if_others_alternate);
    RUN_TEST(test_a_local_fault_does_not_break_a_repeat);
    RUN_TEST(test_the_repeat_must_be_of_the_problem_asked_about);
    RUN_TEST(test_success_and_power_on_forget_the_streaks);
    RUN_TEST(test_a_later_layer_still_replaces_the_screen_at_once);
    RUN_TEST(test_falling_back_waits_for_the_threshold_even_during_setup);
    RUN_TEST(test_a_different_problem_in_the_same_layer_keeps_counting);
    RUN_TEST(test_a_local_fault_keeps_counting);
    RUN_TEST(test_success_forgets_the_failing_layer);
    RUN_TEST(test_during_setup_the_screen_is_drawn_at_the_first_failure);
    RUN_TEST(test_during_setup_the_screen_is_still_drawn_once_per_problem);
    RUN_TEST(test_awaiting_setup_keeps_polling_quickly_for_a_while);
    RUN_TEST(test_awaiting_setup_backs_off_if_nobody_comes);
    RUN_TEST(test_other_problems_use_the_standard_backoff);
    RUN_TEST(test_network_problem_offers_the_wifi_setup_portal);
    RUN_TEST(test_home_assistant_problems_offer_the_address_form);
    RUN_TEST(test_integration_problems_are_fixed_in_home_assistant);
    RUN_TEST(test_recovery_ui_stays_open_ten_minutes);
    return UNITY_END();
}
