#ifndef EINK_CALENDAR_UI_TEXT_H
#define EINK_CALENDAR_UI_TEXT_H

#include "lang.h"

/**
 * Text of the setup screens and of the pages the device serves, in each
 * Language (see lang.h). The error screens have their own tables in
 * error_screen.h.
 *
 * Two kinds of string, with different rules:
 *
 *  - panel_*: drawn with the panel fonts. Plain ASCII only (0x20..0x7E), and
 *    each has a width limit set by where it is drawn — test_ui_text pins both.
 *  - web_*: sent to a browser as UTF-8, so accents are fine. The ones used
 *    inside a double-quoted JavaScript string must not contain a double quote.
 */
struct UiText {
  // --- Setup screen (WiFi setup network + portal page) ---
  const char* panel_setup_title;
  const char* panel_setup_step1;        // left column, Font24
  const char* panel_setup_step1_sub;    // left column, Font20
  const char* panel_setup_no_password;  // left column, Font16
  const char* panel_setup_step2;        // right column, Font24
  const char* panel_setup_step2_hint;   // right column, Font16
  const char* panel_setup_step3;
  const char* panel_setup_step3_sub;
  const char* panel_setup_step4;
  const char* panel_setup_outro1;
  const char* panel_setup_outro2;

  // --- Home Assistant address screen (first setup, HA not found) ---
  const char* panel_ha_title;
  const char* panel_ha_scan1;
  const char* panel_ha_scan2;
  const char* panel_ha_manual;
  const char* panel_ha_step1;
  const char* panel_ha_step2;
  const char* panel_ha_step2_example;
  const char* panel_ha_step3;
  const char* panel_ha_window;
  const char* panel_ha_reopen;

  // --- Home Assistant address form (web page on the device) ---
  const char* web_form_heading;
  const char* web_form_intro;
  const char* web_form_prompt;
  const char* web_form_save;
  const char* web_form_err_required;   // inside a JS string
  const char* web_form_err_scheme;     // inside a JS string
  const char* web_form_err_too_long;   // inside a JS string
  const char* web_invalid_heading;
  const char* web_invalid_body;        // may contain HTML
  const char* web_invalid_back;
  const char* web_saved_heading;
  const char* web_saved_body;

  // --- WiFi portal "Setup" page field labels ---
  const char* web_param_ha_url;
  const char* web_param_refresh;
};

inline const UiText* ui_text(Language lang = FIRMWARE_LANGUAGE) {
  static const UiText en = {
      "E-INK CALENDAR",
      "1. Join the calendar's WiFi",
      "network:",
      "(no password)",
      "2. Open this page:",
      "(or tap the notification)",
      "3. Choose your WiFi network",
      "and enter its password.",
      "4. Tap 'Save'",
      "The calendar will connect",
      "to Home Assistant automatically.",

      "HOME ASSISTANT NOT FOUND",
      "Scan the QR code to enter",
      "the Home Assistant address:",
      "Or enter the address by hand:",
      "1. Open the link above",
      "2. Enter the Home Assistant URL",
      "   (e.g. http://homeassistant.local:8123)",
      "3. Tap 'Save'",
      "Page open for 10 minutes.",
      "Afterwards: unplug the device and plug it back in.",

      "E-Ink Calendar Setup",
      "This display could not reach Home Assistant.",
      "Enter your Home Assistant URL below:",
      "Save",
      "URL is required",
      "URL must start with http:// or https://",
      "URL is too long (max 127 characters)",
      "Invalid URL",
      "The URL must start with <b>http://</b> or <b>https://</b> "
      "and be at most 127 characters.",
      "Go back",
      "Saved!",
      "The display will now connect to Home Assistant.",

      "Home Assistant URL (leave blank for auto-detection)",
      "Refresh interval (minutes)",
  };
  static const UiText fr = {
      "CALENDRIER E-INK",
      "1. Connectez-vous au WiFi",
      "du calendrier:",
      "(pas de mot de passe)",
      "2. Ouvrez cette page:",
      "(ou appuyez sur la notification)",
      "3. Choisissez votre reseau WiFi",
      "et entrez le mot de passe.",
      "4. Appuyez sur 'Save'",
      "Le calendrier se connectera",
      "automatiquement a Home Assistant.",

      "HOME ASSISTANT NON TROUVE",
      "Scannez le code QR pour entrer",
      "l'adresse de Home Assistant:",
      "Ou entrez l'adresse manuellement:",
      "1. Ouvrez le lien ci-dessus",
      "2. Entrez l'adresse (URL) de Home Assistant",
      "   (ex: http://homeassistant.local:8123)",
      "3. Appuyez sur 'Enregistrer'",
      "Page ouverte pendant 10 minutes.",
      "Ensuite: debranchez et rebranchez l'appareil.",

      "Configuration du calendrier E-Ink",
      "Cet \xC3\xA9" "cran n'a pas pu joindre Home Assistant.",
      "Entrez l'adresse (URL) de Home Assistant ci-dessous :",
      "Enregistrer",
      "L'adresse est requise",
      "L'adresse doit commencer par http:// ou https://",
      "L'adresse est trop longue (127 caract\xC3\xA8res maximum)",
      "Adresse invalide",
      "L'adresse doit commencer par <b>http://</b> ou <b>https://</b> "
      "et compter au plus 127 caract\xC3\xA8res.",
      "Retour",
      "Enregistr\xC3\xA9 !",
      "L'\xC3\xA9" "cran va maintenant se connecter \xC3\xA0 Home Assistant.",

      "Adresse de Home Assistant (laisser vide pour la d\xC3\xA9tection automatique)",
      "Intervalle de rafra\xC3\xAE" "chissement (minutes)",
  };
  return lang == LANG_FR ? &fr : &en;
}

#endif  // EINK_CALENDAR_UI_TEXT_H
