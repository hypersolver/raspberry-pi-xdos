// XDOS languages (user 2026-11-23: multi-language with external font files).
//
// SD:/XDOS/XDOS.CFG          LANG=ZH-TW      (missing or EN = built-in English)
// SD:/XDOS/LANG/ZH-TW.TXT    UTF-8 text, one KEY=value per line, '#' starts a comment line.
//                            FONT=16 picks SD:/XDOS/FONTS/XDOS-TC16.bin for the desktop
//                            and as the LVGL theme font (20 picks XDOS-TC20.bin).
// "\n" inside a value is a line break. Unknown keys fall back to the English text,
// so a partial translation is fine. Nothing is built into the kernel image; a new
// language is a text file plus (if needed) a font file on the SD card.
//
// Core 0 only for xdos_lang_load(); xdos_tr() may be called from any core after boot.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
struct _lv_font_t;
int xdos_lang_load(const char *code);              // "EN" or "" = English; returns translated keys, -1 = file missing
const char *xdos_lang_code(void);                  // "EN", "ZH-TW", ...
const char *xdos_tr(const char *key, const char *fallback);
const struct _lv_font_t *xdos_lang_font(void);     // language font, or 0 (built-in fonts)
unsigned xdos_lang_revision(void);                 // changes on every load
#ifdef __cplusplus
}
#endif
