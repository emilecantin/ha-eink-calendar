#ifndef EINK_CALENDAR_LANG_H
#define EINK_CALENDAR_LANG_H

/**
 * Language of everything the firmware shows a person: the panel's setup and
 * error screens, and the pages it serves.
 *
 * Chosen at build time, one language per firmware image:
 *
 *   make build FW_LANG=fr      (or -DEPCAL_LANG_FR in the build flags)
 *
 * English is the default. Both tables are always compiled in — they are a
 * few kilobytes — so the native tests can check every language in one build.
 *
 * Panel text is plain ASCII in every language: the panel fonts only have
 * glyphs for 0x20..0x7E, so French is written without accents there.
 * Serial logs stay in English.
 */
enum Language {
  LANG_EN,
  LANG_FR,
};

#if defined(EPCAL_LANG_FR)
#define FIRMWARE_LANGUAGE LANG_FR
#else
#define FIRMWARE_LANGUAGE LANG_EN
#endif

#endif  // EINK_CALENDAR_LANG_H
