/**
 * Native unit tests for the setup-screen and web-page text (ui_text.h).
 *
 * The strings are drawn at fixed positions with fixed-width fonts, so each
 * has a hard width limit; and the panel fonts only cover plain ASCII. A
 * translation that breaks either would only show up on the panel, as
 * clipped or garbled text — so both are pinned here, for every language.
 *
 * Run with: pio test -e native
 */
#include <unity.h>
#include <string.h>

#include "ui_text.h"

void setUp(void) {}
void tearDown(void) {}

static const Language ALL_LANGUAGES[] = {LANG_EN, LANG_FR};
static const int LANGUAGE_COUNT = sizeof(ALL_LANGUAGES) / sizeof(ALL_LANGUAGES[0]);

// Panel geometry: 1304 px wide; the setup screen's right column starts at
// 702 px. Font24 / Font20 / Font16 are 17 / 14 / 11 px per character.
static const int PANEL_WIDTH = 1304;
static const int RIGHT_COLUMN_X = PANEL_WIDTH / 2 + 50;

static int max_chars(int x_start, int x_end, int char_width) {
    return (x_end - x_start) / char_width;
}

static void check_panel(const char* text, int limit) {
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_TRUE_MESSAGE(strlen(text) > 0, "empty panel string");
    TEST_ASSERT_TRUE_MESSAGE((int)strlen(text) <= limit, text);
    for (const char* c = text; *c; c++) {
        TEST_ASSERT_TRUE_MESSAGE((unsigned char)*c >= 0x20 && (unsigned char)*c <= 0x7E, text);
    }
}

void test_setup_screen_text_fits_its_columns(void) {
    const int left24 = max_chars(50, RIGHT_COLUMN_X, 17);
    const int left20 = max_chars(70, RIGHT_COLUMN_X, 14);
    const int left16 = max_chars(70, RIGHT_COLUMN_X, 11);
    const int right24 = max_chars(RIGHT_COLUMN_X, PANEL_WIDTH, 17);
    const int right16 = max_chars(RIGHT_COLUMN_X, PANEL_WIDTH, 11);
    const int full24 = max_chars(50, PANEL_WIDTH, 17);
    const int full20 = max_chars(70, PANEL_WIDTH, 14);
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        const UiText* t = ui_text(ALL_LANGUAGES[l]);
        check_panel(t->panel_setup_title, full24);
        check_panel(t->panel_setup_step1, left24);
        check_panel(t->panel_setup_step1_sub, left20);
        check_panel(t->panel_setup_no_password, left16);
        check_panel(t->panel_setup_step2, right24);
        check_panel(t->panel_setup_step2_hint, right16);
        check_panel(t->panel_setup_step3, full24);
        check_panel(t->panel_setup_step3_sub, full20);
        check_panel(t->panel_setup_step4, full24);
        check_panel(t->panel_setup_outro1, full20);
        check_panel(t->panel_setup_outro2, full20);
    }
}

void test_home_assistant_address_screen_text_fits(void) {
    const int full24 = max_chars(50, PANEL_WIDTH, 17);
    const int full20 = max_chars(50, PANEL_WIDTH, 14);
    const int full16 = max_chars(50, PANEL_WIDTH, 11);
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        const UiText* t = ui_text(ALL_LANGUAGES[l]);
        check_panel(t->panel_ha_title, full24);
        check_panel(t->panel_ha_scan1, full20);
        check_panel(t->panel_ha_scan2, full20);
        check_panel(t->panel_ha_manual, full20);
        check_panel(t->panel_ha_step1, full16);
        check_panel(t->panel_ha_step2, full16);
        check_panel(t->panel_ha_step2_example, full16);
        check_panel(t->panel_ha_step3, full16);
        check_panel(t->panel_ha_window, full16);
        check_panel(t->panel_ha_reopen, full16);
    }
}

void test_web_text_is_present_and_safe_in_javascript(void) {
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        const UiText* t = ui_text(ALL_LANGUAGES[l]);
        const char* all[] = {
            t->web_form_heading, t->web_form_intro, t->web_form_prompt, t->web_form_save,
            t->web_form_err_required, t->web_form_err_scheme, t->web_form_err_too_long,
            t->web_invalid_heading, t->web_invalid_body, t->web_invalid_back,
            t->web_saved_heading, t->web_saved_body,
            t->web_param_ha_url, t->web_param_refresh,
        };
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
            TEST_ASSERT_NOT_NULL(all[i]);
            TEST_ASSERT_TRUE(strlen(all[i]) > 0);
        }
        // These sit inside a double-quoted JavaScript string.
        const char* in_js[] = {t->web_form_err_required, t->web_form_err_scheme,
                               t->web_form_err_too_long};
        for (size_t i = 0; i < 3; i++) {
            TEST_ASSERT_NULL_MESSAGE(strchr(in_js[i], '"'), in_js[i]);
            TEST_ASSERT_NULL_MESSAGE(strchr(in_js[i], '\\'), in_js[i]);
            TEST_ASSERT_NULL_MESSAGE(strchr(in_js[i], '<'), in_js[i]);
        }
    }
}

void test_the_form_button_named_on_the_panel_is_the_one_on_the_page(void) {
    // "3. Tap 'Save'" must name the button the page actually shows.
    for (int l = 0; l < LANGUAGE_COUNT; l++) {
        const UiText* t = ui_text(ALL_LANGUAGES[l]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(t->panel_ha_step3, t->web_form_save),
                                     t->panel_ha_step3);
    }
}

void test_languages_are_actually_different(void) {
    const UiText* en = ui_text(LANG_EN);
    const UiText* fr = ui_text(LANG_FR);
    TEST_ASSERT_TRUE(strcmp(en->panel_setup_step1, fr->panel_setup_step1) != 0);
    TEST_ASSERT_TRUE(strcmp(en->panel_ha_title, fr->panel_ha_title) != 0);
    TEST_ASSERT_TRUE(strcmp(en->web_form_save, fr->web_form_save) != 0);
}

void test_the_default_language_is_the_build_option(void) {
    TEST_ASSERT_EQUAL_PTR(ui_text(FIRMWARE_LANGUAGE), ui_text());
}

int main(int argc, char** argv) {
    UNITY_BEGIN();
    RUN_TEST(test_setup_screen_text_fits_its_columns);
    RUN_TEST(test_home_assistant_address_screen_text_fits);
    RUN_TEST(test_web_text_is_present_and_safe_in_javascript);
    RUN_TEST(test_the_form_button_named_on_the_panel_is_the_one_on_the_page);
    RUN_TEST(test_languages_are_actually_different);
    RUN_TEST(test_the_default_language_is_the_build_option);
    return UNITY_END();
}
