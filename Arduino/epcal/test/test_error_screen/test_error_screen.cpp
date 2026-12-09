/**
 * Native unit tests for the error screen content (error_screen.h).
 *
 * Every problem gets the same screen layout: which layer failed (three
 * status rows), why, how to recover, the raw error code, and — where the
 * fix is on the device — a QR code. A device that can't reach Home
 * Assistant has no other way to explain itself, so the text is pinned.
 *
 * Run with: pio test -e native
 */
#include <unity.h>
#include <string.h>

#include "error_screen.h"

void setUp(void) {}
void tearDown(void) {}

static const int TLS_EOF = -29312;  // mbedTLS -0x7280

static ErrorContext context_for(Problem problem) {
    ErrorContext ctx = {};
    ctx.problem = problem;
    ctx.http_code = -1;
    ctx.tls_error = 0;
    ctx.reply_text = NULL;
    ctx.wifi_ssid = "HomeWiFi";
    ctx.device_ip = "192.168.1.149";
    ctx.ha_url = "https://ha.example.com:8123";
    ctx.setup_ap_name = "EinkCal-Setup";
    return ctx;
}

static ErrorScreen build_in(const ErrorContext& ctx, Language lang) {
    ErrorScreen screen;
    memset(&screen, 0x5A, sizeof(screen));  // must not rely on zeroed memory
    error_screen_build(&ctx, &screen, lang);
    return screen;
}

// The wording tests below pin the English text, whatever language this
// build of the tests defaults to.
static ErrorScreen build(const ErrorContext& ctx) {
    return build_in(ctx, LANG_EN);
}

static bool body_contains(const ErrorScreen& screen, const char* needle) {
    for (int i = 0; i < screen.line_count; i++) {
        if (strstr(screen.lines[i], needle)) return true;
    }
    return false;
}

static const Problem ALL_PROBLEMS[] = {
    PROBLEM_WIFI_FAILED,     PROBLEM_HA_NAME_NOT_FOUND, PROBLEM_HA_NO_ANSWER,
    PROBLEM_HA_TLS_REJECTED, PROBLEM_HA_WRONG_ADDRESS,  PROBLEM_NOT_INSTALLED,
    PROBLEM_AWAITING_SETUP,  PROBLEM_DEVICE_UNKNOWN,    PROBLEM_HA_ERROR,
    PROBLEM_BAD_REPLY,       PROBLEM_DOWNLOAD_FAILED,
};
static const int PROBLEM_COUNT = sizeof(ALL_PROBLEMS) / sizeof(ALL_PROBLEMS[0]);

// --- Title and status rows: which layer failed ---

void test_title_names_the_failing_layer(void) {
    TEST_ASSERT_EQUAL_STRING("Problem: WiFi network",
                             build(context_for(PROBLEM_WIFI_FAILED)).title);
    TEST_ASSERT_EQUAL_STRING("Problem: Home Assistant connection",
                             build(context_for(PROBLEM_HA_NO_ANSWER)).title);
    TEST_ASSERT_EQUAL_STRING("Problem: E-Ink Calendar integration",
                             build(context_for(PROBLEM_HA_ERROR)).title);
}

void test_network_problem_status_rows(void) {
    ErrorScreen screen = build(context_for(PROBLEM_WIFI_FAILED));
    TEST_ASSERT_EQUAL_STRING("WiFi:            FAILED", screen.status[0]);
    TEST_ASSERT_EQUAL_STRING("Home Assistant:  not reached", screen.status[1]);
    TEST_ASSERT_EQUAL_STRING("Integration:     not reached", screen.status[2]);
}

void test_home_assistant_problem_shows_wifi_worked(void) {
    // The point of the rows: WiFi is fine, it's Home Assistant that isn't.
    ErrorScreen screen = build(context_for(PROBLEM_HA_TLS_REJECTED));
    TEST_ASSERT_EQUAL_STRING("WiFi:            OK (HomeWiFi, IP 192.168.1.149)",
                             screen.status[0]);
    TEST_ASSERT_EQUAL_STRING("Home Assistant:  FAILED", screen.status[1]);
    TEST_ASSERT_EQUAL_STRING("Integration:     not reached", screen.status[2]);
}

void test_integration_problem_shows_home_assistant_worked(void) {
    ErrorScreen screen = build(context_for(PROBLEM_HA_ERROR));
    TEST_ASSERT_EQUAL_STRING("WiFi:            OK (HomeWiFi, IP 192.168.1.149)",
                             screen.status[0]);
    TEST_ASSERT_EQUAL_STRING("Home Assistant:  OK", screen.status[1]);
    TEST_ASSERT_EQUAL_STRING("Integration:     FAILED", screen.status[2]);
}

void test_awaiting_setup_is_not_called_a_failure(void) {
    ErrorScreen screen = build(context_for(PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_EQUAL_STRING("Integration:     WAITING FOR SETUP", screen.status[2]);
}

// --- Cause and recovery text ---

void test_tls_screen_names_the_fix(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_TLS_REJECTED);
    ctx.tls_error = TLS_EOF;
    ErrorScreen screen = build(ctx);
    TEST_ASSERT_TRUE(body_contains(screen, "only supports TLS 1.2"));
    TEST_ASSERT_TRUE(body_contains(screen, "change it to Intermediate"));
    TEST_ASSERT_TRUE(body_contains(screen, "HTTP server > SSL/TLS."));
}

void test_name_not_found_points_at_a_typo(void) {
    ErrorScreen screen = build(context_for(PROBLEM_HA_NAME_NOT_FOUND));
    TEST_ASSERT_TRUE(body_contains(screen, "could not be found (DNS)"));
    TEST_ASSERT_TRUE(body_contains(screen, "typo"));
}

void test_awaiting_setup_says_where_to_add_the_device(void) {
    ErrorScreen screen = build(context_for(PROBLEM_AWAITING_SETUP));
    TEST_ASSERT_TRUE(body_contains(screen, "Settings > Devices & services"));
}

void test_not_installed_also_suggests_checking_the_address(void) {
    // Another web server at the stored address looks exactly like this.
    ErrorScreen screen = build(context_for(PROBLEM_NOT_INSTALLED));
    TEST_ASSERT_TRUE(body_contains(screen, "Install the integration"));
    TEST_ASSERT_TRUE(body_contains(screen, "address below is the right one."));
}

void test_address_is_shown_whenever_wifi_worked(void) {
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorScreen screen = build(context_for(ALL_PROBLEMS[i]));
        bool expected = ALL_PROBLEMS[i] != PROBLEM_WIFI_FAILED;
        TEST_ASSERT_EQUAL_MESSAGE(
            expected, body_contains(screen, "Address: https://ha.example.com:8123"),
            error_problem_name(ALL_PROBLEMS[i]));
    }
}

void test_wifi_screen_names_the_network(void) {
    ErrorScreen screen = build(context_for(PROBLEM_WIFI_FAILED));
    TEST_ASSERT_TRUE(body_contains(screen, "HomeWiFi"));
}

// --- Error code line ---

void test_code_always_starts_with_the_problem_name(void) {
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorScreen screen = build(context_for(ALL_PROBLEMS[i]));
        char expected[64];
        snprintf(expected, sizeof(expected), "Code: %s",
                 error_problem_name(ALL_PROBLEMS[i]));
        TEST_ASSERT_EQUAL_STRING_LEN(expected, screen.code, strlen(expected));
    }
}

void test_code_shows_tls_error_in_hex(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_TLS_REJECTED);
    ctx.tls_error = TLS_EOF;
    TEST_ASSERT_EQUAL_STRING("Code: ha_tls_rejected, TLS -0x7280", build(ctx).code);
}

void test_code_shows_http_status_and_reply_text(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = 503;
    ctx.reply_text = "Device not ready";
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 503 (Device not ready)",
                             build(ctx).code);
}

void test_code_shows_http_status_without_reply_text(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = 500;
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 500", build(ctx).code);

    ctx.reply_text = "";
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 500", build(ctx).code);
}

void test_code_shows_http_client_error(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = -11;
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP client -11", build(ctx).code);
}

void test_code_omits_http_client_detail_when_tls_explains_it(void) {
    // -1 adds nothing next to the TLS code.
    ErrorContext ctx = context_for(PROBLEM_HA_TLS_REJECTED);
    ctx.http_code = -1;
    ctx.tls_error = TLS_EOF;
    TEST_ASSERT_NULL(strstr(build(ctx).code, "HTTP client"));
}

void test_code_has_no_detail_when_none_exists(void) {
    ErrorContext ctx = context_for(PROBLEM_WIFI_FAILED);
    ctx.http_code = 0;
    TEST_ASSERT_EQUAL_STRING("Code: wifi_failed", build(ctx).code);

    ctx = context_for(PROBLEM_AWAITING_SETUP);
    ctx.http_code = 200;
    TEST_ASSERT_EQUAL_STRING("Code: awaiting_setup", build(ctx).code);
}

void test_reply_text_is_sanitised(void) {
    // HA's reply is untrusted: an HTML error page must not garble the panel.
    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = 502;
    ctx.reply_text = "Bad\r\nGateway\t\x01<html>";
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 502 (Bad Gateway <html>)",
                             build(ctx).code);
}

void test_long_reply_text_is_cut_to_fit(void) {
    char reply[300];
    memset(reply, 'x', sizeof(reply) - 1);
    reply[sizeof(reply) - 1] = '\0';

    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = 500;
    ctx.reply_text = reply;
    ErrorScreen screen = build(ctx);
    // Filled to the limit, and the closing parenthesis still made it.
    TEST_ASSERT_EQUAL(ERROR_SCREEN_LINE_CHARS, strlen(screen.code));
    TEST_ASSERT_EQUAL(')', screen.code[ERROR_SCREEN_LINE_CHARS - 1]);
}

void test_reply_text_edge_cases(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_ERROR);
    ctx.http_code = 500;

    ctx.reply_text = " \r\n\t ";  // whitespace only: no empty parentheses
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 500", build(ctx).code);

    ctx.reply_text = "  \n Not ready";  // leading whitespace dropped
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 500 (Not ready)", build(ctx).code);

    ctx.reply_text = "Erreur r\xC3\xA9seau";  // UTF-8 bytes are not drawable
    TEST_ASSERT_EQUAL_STRING("Code: ha_error, HTTP 500 (Erreur r seau)", build(ctx).code);
}

// The panel font only has glyphs for 0x20..0x7E, and the drawing routine
// does not range-check: any other byte draws garbage or reads wild memory.
static void assert_drawable(const char* text) {
    for (const char* c = text; *c; c++) {
        unsigned char byte = (unsigned char)*c;
        TEST_ASSERT_TRUE_MESSAGE(byte >= 0x20 && byte <= 0x7E, text);
    }
}

void test_every_drawn_string_is_drawable(void) {
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorContext ctx = context_for(ALL_PROBLEMS[i]);
        ctx.wifi_ssid = "R\xC3\xA9seau \xF0\x9F\x8F\xA0\x01";      // accents, emoji, control
        ctx.device_ip = "192.168.1.149\n";
        ctx.ha_url = "https://ma\xC3\xAEson.example:8123\t";
        ctx.setup_ap_name = "Einkcal\xE2\x80\x93Setup";
        ctx.http_code = 502;
        ctx.reply_text = "<h1>\xC3\x89" "chec</h1>\r\n";
        ErrorScreen screen = build(ctx);

        assert_drawable(screen.title);
        for (int row = 0; row < 3; row++) assert_drawable(screen.status[row]);
        for (int line = 0; line < screen.line_count; line++) assert_drawable(screen.lines[line]);
        assert_drawable(screen.qr_caption[0]);
        assert_drawable(screen.qr_caption[1]);
        assert_drawable(screen.code);
        assert_drawable(screen.retry);
    }
}

void test_qr_payload_keeps_the_real_network_name(void) {
    // The QR is scanned, not drawn as text: it must carry the exact name.
    ErrorContext ctx = context_for(PROBLEM_WIFI_FAILED);
    ctx.setup_ap_name = "Einkcal\xE2\x80\x93Setup";
    TEST_ASSERT_EQUAL_STRING("WIFI:T:nopass;S:Einkcal\xE2\x80\x93Setup;;",
                             build(ctx).qr_payload);
}

void test_long_network_name_never_hides_the_device_ip(void) {
    // The IP is what the user types if the QR scan fails.
    ErrorContext ctx = context_for(PROBLEM_HA_NO_ANSWER);
    ctx.wifi_ssid = "a-very-long-network-name-of-32-ch";
    ctx.device_ip = "255.255.255.255";
    ErrorScreen screen = build(ctx);
    TEST_ASSERT_NOT_NULL(strstr(screen.status[0], "IP 255.255.255.255)"));
}

void test_no_screen_says_to_hold_boot_while_powering_up(void) {
    // BOOT is the ESP32 download-mode strap: held at the instant power is
    // applied, the chip enters the bootloader and the firmware never runs.
    for (int p = PROBLEM_WIFI_FAILED; p <= PROBLEM_DOWNLOAD_FAILED; p++) {
        ErrorScreen screen = build(context_for((Problem)p));
        TEST_ASSERT_FALSE(body_contains(screen, "while powering up"));
        TEST_ASSERT_NULL(strstr(screen.qr_caption[1], "while powering up"));
    }
}

void test_address_problems_without_a_qr_say_how_to_change_it(void) {
    // These screens say "check the address" but offer no QR code.
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_NOT_INSTALLED)),
                                   "power up, then hold the BOOT button within 3 seconds."));
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_BAD_REPLY)),
                                   "power up, then hold the BOOT button within 3 seconds."));
}

void test_scheme_mixups_are_hinted(void) {
    // https:// to a plain-HTTP port fails the handshake; http:// to an HTTPS
    // proxy redirects. Both look like something else unless we say so.
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_HA_TLS_REJECTED)),
                                   "http:// or https://"));
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_HA_WRONG_ADDRESS)),
                                   "http:// or https://"));
}

// --- QR code: recovery on the device ---

void test_home_assistant_problems_link_to_the_device_page(void) {
    const Problem ha_problems[] = {
        PROBLEM_HA_NAME_NOT_FOUND, PROBLEM_HA_NO_ANSWER,
        PROBLEM_HA_TLS_REJECTED,   PROBLEM_HA_WRONG_ADDRESS,
    };
    for (int i = 0; i < 4; i++) {
        ErrorScreen screen = build(context_for(ha_problems[i]));
        TEST_ASSERT_EQUAL_STRING("http://192.168.1.149", screen.qr_payload);
        TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[0],
                                    "change the Home Assistant address"));
        TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[0], "10 minutes"));
        TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[1], "BOOT"));
    }
}

void test_network_problem_links_to_the_setup_network(void) {
    ErrorScreen screen = build(context_for(PROBLEM_WIFI_FAILED));
    TEST_ASSERT_EQUAL_STRING("WIFI:T:nopass;S:EinkCal-Setup;;", screen.qr_payload);
    TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[0], "EinkCal-Setup"));
    TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[0], "10 minutes"));
    TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[1], "BOOT"));
}

void test_integration_problems_have_no_qr(void) {
    // Nothing to change on the device: the fix is in Home Assistant.
    const Problem integration_problems[] = {
        PROBLEM_NOT_INSTALLED, PROBLEM_AWAITING_SETUP, PROBLEM_DEVICE_UNKNOWN,
        PROBLEM_HA_ERROR,      PROBLEM_BAD_REPLY,      PROBLEM_DOWNLOAD_FAILED,
    };
    for (int i = 0; i < 6; i++) {
        ErrorScreen screen = build(context_for(integration_problems[i]));
        TEST_ASSERT_EQUAL_STRING("", screen.qr_payload);
        TEST_ASSERT_EQUAL_STRING("", screen.qr_caption[0]);
        TEST_ASSERT_EQUAL_STRING("", screen.qr_caption[1]);
    }
}

void test_qr_window_matches_the_policy(void) {
    // The caption promises a duration; the policy decides it.
    TEST_ASSERT_EQUAL_UINT32(600, ERROR_RECOVERY_UI_WINDOW_S);
}

// --- Retry line ---

void test_retry_line_states_the_slowest_cadence(void) {
    // The screen is drawn once and stays up while retries back off, so it
    // states the bound that remains true: the policy's cap.
    TEST_ASSERT_EQUAL_UINT32(900, error_retry_delay(1000));
    TEST_ASSERT_EQUAL_STRING(
        "Retrying at least every 15 minutes. The calendar returns once fixed.",
        build(context_for(PROBLEM_HA_NO_ANSWER)).retry);
}

// --- Fit and robustness ---

// snprintf caps every line, so a bare length check can never fail. What must
// hold is that no *fixed* sentence is cut: every body line has to end in
// sentence punctuation, which a truncated line would not (the only variable
// line, "Address: ...", is exempt — an overlong URL may be cut).
// --- Languages: every screen exists in each, within the same limits ---

static const Language ALL_LANGUAGES[] = {LANG_EN, LANG_FR};
static const int LANGUAGE_COUNT = sizeof(ALL_LANGUAGES) / sizeof(ALL_LANGUAGES[0]);

static bool is_drawable(const char* text) {
    for (; *text; text++) {
        if ((unsigned char)*text < 0x20 || (unsigned char)*text > 0x7E) return false;
    }
    return true;
}

void test_every_language_fits_the_panel(void) {
    // Longest realistic variable parts: nothing fixed may be pushed off.
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        const char* address_prefix = error_screen_text(ALL_LANGUAGES[l])->address;
        size_t prefix_len = strcspn(address_prefix, "%");
        for (int i = 0; i < PROBLEM_COUNT; i++) {
            ErrorContext ctx = context_for(ALL_PROBLEMS[i]);
            ctx.tls_error = -0x7FFF;
            ErrorScreen screen = build_in(ctx, ALL_LANGUAGES[l]);
            const char* name = error_problem_name(ALL_PROBLEMS[i]);

            TEST_ASSERT_TRUE_MESSAGE(strlen(screen.title) > 0, name);
            TEST_ASSERT_TRUE_MESSAGE(strlen(screen.title) <= ERROR_SCREEN_TITLE_CHARS,
                                     screen.title);
            TEST_ASSERT_TRUE_MESSAGE(screen.line_count > 0, name);
            TEST_ASSERT_TRUE_MESSAGE(screen.line_count <= ERROR_SCREEN_MAX_LINES, name);
            for (int s = 0; s < 3; s++) {
                TEST_ASSERT_TRUE_MESSAGE(strlen(screen.status[s]) < ERROR_SCREEN_LINE_CHARS,
                                         screen.status[s]);
            }
            for (int line = 0; line < screen.line_count; line++) {
                const char* text = screen.lines[line];
                size_t len = strlen(text);
                TEST_ASSERT_TRUE_MESSAGE(len > 0, name);
                TEST_ASSERT_TRUE_MESSAGE(len < ERROR_SCREEN_LINE_CHARS, text);
                TEST_ASSERT_TRUE_MESSAGE(is_drawable(text), text);
                if (strncmp(text, address_prefix, prefix_len) == 0) continue;
                if (text[len - 1] != '.') {
                    TEST_ASSERT_TRUE_MESSAGE(line < screen.line_count - 1, text);
                }
            }
            for (int c = 0; c < 2; c++) {
                size_t len = strlen(screen.qr_caption[c]);
                TEST_ASSERT_TRUE_MESSAGE(len < ERROR_SCREEN_LINE_CHARS, screen.qr_caption[c]);
                TEST_ASSERT_TRUE_MESSAGE(is_drawable(screen.qr_caption[c]), screen.qr_caption[c]);
                if (len > 0) {
                    TEST_ASSERT_EQUAL_MESSAGE('.', screen.qr_caption[c][len - 1],
                                              screen.qr_caption[c]);
                }
            }
            size_t retry_len = strlen(screen.retry);
            TEST_ASSERT_TRUE_MESSAGE(retry_len < ERROR_SCREEN_LINE_CHARS, screen.retry);
            TEST_ASSERT_EQUAL_MESSAGE('.', screen.retry[retry_len - 1], screen.retry);
            TEST_ASSERT_TRUE_MESSAGE(is_drawable(screen.retry), screen.retry);
            TEST_ASSERT_TRUE_MESSAGE(is_drawable(screen.title), screen.title);
        }
    }
}

void test_a_long_network_name_fits_in_every_language(void) {
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        ErrorContext ctx = context_for(PROBLEM_WIFI_FAILED);
        ctx.wifi_ssid = "12345678901234567890123456789012";  // 32: the maximum
        ErrorScreen screen = build_in(ctx, ALL_LANGUAGES[l]);
        size_t len = strlen(screen.lines[0]);
        TEST_ASSERT_TRUE_MESSAGE(len < ERROR_SCREEN_LINE_CHARS, screen.lines[0]);
        TEST_ASSERT_EQUAL_MESSAGE('.', screen.lines[0][len - 1], screen.lines[0]);
    }
}

void test_languages_differ_only_in_prose(void) {
    // What is scanned or looked up must be identical: QR payload, code line.
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorContext ctx = context_for(ALL_PROBLEMS[i]);
        ctx.tls_error = TLS_EOF;
        ErrorScreen en = build_in(ctx, LANG_EN);
        ErrorScreen fr = build_in(ctx, LANG_FR);
        TEST_ASSERT_EQUAL_STRING(en.qr_payload, fr.qr_payload);
        TEST_ASSERT_EQUAL_STRING(en.code, fr.code);
        TEST_ASSERT_EQUAL(en.line_count, fr.line_count);
        TEST_ASSERT_TRUE(strcmp(en.title, fr.title) != 0);
        TEST_ASSERT_TRUE(strcmp(en.lines[0], fr.lines[0]) != 0);
        TEST_ASSERT_TRUE(strcmp(en.retry, fr.retry) != 0);
    }
}

// The formats are no longer literals, so the compiler can't check them: a
// translation with %u where the code passes a string would crash on the
// device. Every language must use the same conversions in the same order.
static void conversions_of(const char* fmt, char* out, size_t out_size) {
    size_t n = 0;
    for (const char* c = fmt; *c && n + 2 < out_size; c++) {
        if (*c != '%') continue;
        c++;
        while (*c && strchr(".0123456789", *c)) c++;  // precision / width
        out[n++] = *c ? *c : '?';
        if (!*c) break;
    }
    out[n] = '\0';
}

static void assert_same_conversions(const char* en, const char* fr, const char* expected) {
    char a[16], b[16];
    conversions_of(en, a, sizeof(a));
    conversions_of(fr, b, sizeof(b));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(expected, a, en);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(expected, b, fr);
}

void test_every_language_uses_the_same_format_arguments(void) {
    const ErrorText* en = error_screen_text(LANG_EN);
    const ErrorText* fr = error_screen_text(LANG_FR);
    assert_same_conversions(en->status_wifi, fr->status_wifi, "s");
    assert_same_conversions(en->status_wifi_detail, fr->status_wifi_detail, "sss");
    assert_same_conversions(en->status_home_assistant, fr->status_home_assistant, "s");
    assert_same_conversions(en->status_integration, fr->status_integration, "s");
    assert_same_conversions(en->address, fr->address, "s");
    assert_same_conversions(en->caption_wifi, fr->caption_wifi, "su");
    assert_same_conversions(en->caption_form, fr->caption_form, "u");
    assert_same_conversions(en->retry, fr->retry, "u");
    assert_same_conversions(en->change_address, fr->change_address, "");
    assert_same_conversions(en->caption_later, fr->caption_later, "");

    // Problem lines: at most one %s (the network name), nothing else.
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        for (int i = 0; i < PROBLEM_COUNT; i++) {
            const char* const* lines =
                error_screen_problem_lines(ALL_LANGUAGES[l], ALL_PROBLEMS[i]);
            TEST_ASSERT_NOT_NULL(lines);
            for (; *lines; lines++) {
                char conv[16];
                conversions_of(*lines, conv, sizeof(conv));
                TEST_ASSERT_TRUE_MESSAGE(strcmp(conv, "") == 0 || strcmp(conv, "s") == 0,
                                         *lines);
            }
        }
    }
}

void test_french_screen_reads_as_french(void) {
    ErrorContext ctx = context_for(PROBLEM_HA_TLS_REJECTED);
    ctx.tls_error = TLS_EOF;
    ErrorScreen screen = build_in(ctx, LANG_FR);
    TEST_ASSERT_EQUAL_STRING("Probleme: connexion Home Assistant", screen.title);
    TEST_ASSERT_EQUAL_STRING("WiFi:            OK (HomeWiFi, IP 192.168.1.149)", screen.status[0]);
    TEST_ASSERT_EQUAL_STRING("Home Assistant:  ECHEC", screen.status[1]);
    TEST_ASSERT_EQUAL_STRING("Integration:     non atteint", screen.status[2]);
    TEST_ASSERT_TRUE(body_contains(screen, "TLS 1.2"));
    TEST_ASSERT_TRUE(body_contains(screen, "Adresse: https://ha.example.com:8123"));
    TEST_ASSERT_EQUAL_STRING("Code: ha_tls_rejected, TLS -0x7280", screen.code);
    TEST_ASSERT_NOT_NULL(strstr(screen.qr_caption[0], "10 min"));
    TEST_ASSERT_NOT_NULL(strstr(screen.retry, "15 minutes"));
}

void test_the_default_language_is_the_build_option(void) {
    ErrorContext ctx = context_for(PROBLEM_WIFI_FAILED);
    ErrorScreen by_default;
    error_screen_build(&ctx, &by_default);
    ErrorScreen expected = build_in(ctx, FIRMWARE_LANGUAGE);
    TEST_ASSERT_EQUAL_STRING(expected.title, by_default.title);
}

void test_every_title_fits_at_double_size(void) {
    // The title is drawn at twice the body size, so it has half the room.
    for (int p = PROBLEM_WIFI_FAILED; p <= PROBLEM_DOWNLOAD_FAILED; p++) {
        ErrorScreen screen = build(context_for((Problem)p));
        TEST_ASSERT_TRUE(strlen(screen.title) > 0);
        TEST_ASSERT_TRUE(strlen(screen.title) <= ERROR_SCREEN_TITLE_CHARS);
    }
}

void test_no_fixed_sentence_is_truncated(void) {
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorContext ctx = context_for(ALL_PROBLEMS[i]);
        ctx.tls_error = -0x7FFF;
        ErrorScreen screen = build(ctx);
        const char* name = error_problem_name(ALL_PROBLEMS[i]);

        TEST_ASSERT_TRUE_MESSAGE(screen.line_count > 0, name);
        TEST_ASSERT_TRUE_MESSAGE(screen.line_count <= ERROR_SCREEN_MAX_LINES, name);
        for (int line = 0; line < screen.line_count; line++) {
            const char* text = screen.lines[line];
            size_t len = strlen(text);
            TEST_ASSERT_TRUE_MESSAGE(len > 0, name);
            TEST_ASSERT_TRUE_MESSAGE(len < ERROR_SCREEN_LINE_CHARS, text);
            if (strncmp(text, "Address: ", 9) == 0) continue;
            char last = text[len - 1];
            // Sentences end in '.', or wrap onto the next line mid-sentence
            // (then they must not be the final line).
            if (last != '.') {
                TEST_ASSERT_TRUE_MESSAGE(line < screen.line_count - 1, text);
            }
        }
        for (int row = 0; row < 2; row++) {
            size_t len = strlen(screen.qr_caption[row]);
            TEST_ASSERT_TRUE_MESSAGE(len < ERROR_SCREEN_LINE_CHARS, name);
            if (len > 0) {
                TEST_ASSERT_EQUAL_MESSAGE('.', screen.qr_caption[row][len - 1], name);
            }
        }
    }
}

void test_lines_are_wrapped_sentences_not_cut_ones(void) {
    // Pin the final words of the longest fixed lines, which a silent
    // truncation would remove.
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_HA_NO_ANSWER)),
                                   "(refused or timed out)."));
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_HA_WRONG_ADDRESS)),
                                   "not a proxy or another service."));
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_DOWNLOAD_FAILED)),
                                   "the calendar image failed."));
    TEST_ASSERT_TRUE(body_contains(build(context_for(PROBLEM_WIFI_FAILED)),
                                   "with the QR code below."));
}

void test_overlong_inputs_still_fit(void) {
    char long_url[128];
    memset(long_url, 'a', sizeof(long_url) - 1);
    long_url[sizeof(long_url) - 1] = '\0';
    memcpy(long_url, "https://", 8);

    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorContext ctx = context_for(ALL_PROBLEMS[i]);
        ctx.ha_url = long_url;
        ctx.wifi_ssid = "a-very-long-network-name-that-is-32c";
        ctx.device_ip = "255.255.255.255";
        ErrorScreen screen = build(ctx);

        TEST_ASSERT_TRUE(strlen(screen.title) <= ERROR_SCREEN_LINE_CHARS);
        for (int row = 0; row < 3; row++) {
            TEST_ASSERT_TRUE(strlen(screen.status[row]) <= ERROR_SCREEN_LINE_CHARS);
        }
        for (int line = 0; line < screen.line_count; line++) {
            TEST_ASSERT_TRUE(strlen(screen.lines[line]) <= ERROR_SCREEN_LINE_CHARS);
        }
        TEST_ASSERT_TRUE(strlen(screen.code) <= ERROR_SCREEN_LINE_CHARS);
        TEST_ASSERT_TRUE(strlen(screen.retry) <= ERROR_SCREEN_LINE_CHARS);
    }
}

void test_missing_inputs_do_not_crash(void) {
    for (int i = 0; i < PROBLEM_COUNT; i++) {
        ErrorContext ctx = {};
        ctx.problem = ALL_PROBLEMS[i];
        ErrorScreen screen = build(ctx);
        TEST_ASSERT_TRUE(strlen(screen.title) > 0);
        TEST_ASSERT_TRUE(screen.line_count > 0);
    }
}

void test_lines_beyond_the_maximum_are_dropped(void) {
    ErrorScreen screen;
    screen.line_count = 0;
    for (int i = 0; i < ERROR_SCREEN_MAX_LINES + 3; i++) {
        error_screen_add_line(&screen, "line %d", i);
    }
    TEST_ASSERT_EQUAL(ERROR_SCREEN_MAX_LINES, screen.line_count);
}

int main(int argc, char** argv) {
    UNITY_BEGIN();
    RUN_TEST(test_title_names_the_failing_layer);
    RUN_TEST(test_network_problem_status_rows);
    RUN_TEST(test_home_assistant_problem_shows_wifi_worked);
    RUN_TEST(test_integration_problem_shows_home_assistant_worked);
    RUN_TEST(test_awaiting_setup_is_not_called_a_failure);
    RUN_TEST(test_tls_screen_names_the_fix);
    RUN_TEST(test_name_not_found_points_at_a_typo);
    RUN_TEST(test_awaiting_setup_says_where_to_add_the_device);
    RUN_TEST(test_not_installed_also_suggests_checking_the_address);
    RUN_TEST(test_address_is_shown_whenever_wifi_worked);
    RUN_TEST(test_wifi_screen_names_the_network);
    RUN_TEST(test_code_always_starts_with_the_problem_name);
    RUN_TEST(test_code_shows_tls_error_in_hex);
    RUN_TEST(test_code_shows_http_status_and_reply_text);
    RUN_TEST(test_code_shows_http_status_without_reply_text);
    RUN_TEST(test_code_shows_http_client_error);
    RUN_TEST(test_code_omits_http_client_detail_when_tls_explains_it);
    RUN_TEST(test_code_has_no_detail_when_none_exists);
    RUN_TEST(test_reply_text_is_sanitised);
    RUN_TEST(test_long_reply_text_is_cut_to_fit);
    RUN_TEST(test_home_assistant_problems_link_to_the_device_page);
    RUN_TEST(test_network_problem_links_to_the_setup_network);
    RUN_TEST(test_integration_problems_have_no_qr);
    RUN_TEST(test_qr_window_matches_the_policy);
    RUN_TEST(test_retry_line_states_the_slowest_cadence);
    RUN_TEST(test_reply_text_edge_cases);
    RUN_TEST(test_every_drawn_string_is_drawable);
    RUN_TEST(test_qr_payload_keeps_the_real_network_name);
    RUN_TEST(test_long_network_name_never_hides_the_device_ip);
    RUN_TEST(test_no_screen_says_to_hold_boot_while_powering_up);
    RUN_TEST(test_address_problems_without_a_qr_say_how_to_change_it);
    RUN_TEST(test_scheme_mixups_are_hinted);
    RUN_TEST(test_every_language_fits_the_panel);
    RUN_TEST(test_a_long_network_name_fits_in_every_language);
    RUN_TEST(test_languages_differ_only_in_prose);
    RUN_TEST(test_every_language_uses_the_same_format_arguments);
    RUN_TEST(test_french_screen_reads_as_french);
    RUN_TEST(test_the_default_language_is_the_build_option);
    RUN_TEST(test_every_title_fits_at_double_size);
    RUN_TEST(test_no_fixed_sentence_is_truncated);
    RUN_TEST(test_lines_are_wrapped_sentences_not_cut_ones);
    RUN_TEST(test_overlong_inputs_still_fit);
    RUN_TEST(test_missing_inputs_do_not_crash);
    RUN_TEST(test_lines_beyond_the_maximum_are_dropped);
    return UNITY_END();
}
