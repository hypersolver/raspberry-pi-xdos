// XDOS languages: see xdos_lang_api.h. User 2026-11-23 23:07.
#include "xdos_lang_api.h"
#include <lvgl/lvgl.h>
#include <fatfs/ff.h>
#include <circle/logger.h>
#include <circle/multicore.h>
#include <circle/alloc.h>
#include <circle/util.h>
#include <string.h>
#include <strings.h>

extern "C" const lv_font_t *xdos_lv_font_tc(int px);

namespace {
constexpr unsigned MaxBytes = 64 * 1024;     // one language file
constexpr unsigned MaxKeys = 1024;
constexpr unsigned Buckets = 2048;           // open addressing, power of two

char *text;                                  // the file, split in place
const char *keys[MaxKeys], *values[MaxKeys];
unsigned short table[Buckets];               // index+1, 0 = empty
unsigned count;
char code[16] = "EN";
const lv_font_t *font;
volatile unsigned revision;

unsigned Hash(const char *s)
{
    unsigned h = 2166136261u;
    while (*s) h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

char *Trim(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) --end;
    *end = 0;
    return s;
}

void Unescape(char *s)   // "\n" -> line break, "\\" -> backslash
{
    char *out = s;
    for (; *s; ++s) {
        if (*s == '\\' && s[1] == 'n') { *out++ = '\n'; ++s; }
        else if (*s == '\\' && s[1] == '\\') { *out++ = '\\'; ++s; }
        else *out++ = *s;
    }
    *out = 0;
}

void Clear()
{
    // Strings handed out earlier stay valid: the old buffer is kept until the next
    // load replaces it once more (two generations), so a frame being drawn never
    // reads freed memory.
    static char *previous;
    free(previous);
    previous = text;
    text = nullptr;
    count = 0;
    memset(table, 0, sizeof table);
}

void Add(const char *key, const char *value)
{
    if (count >= MaxKeys) return;
    unsigned slot = Hash(key) & (Buckets - 1);
    while (table[slot]) {
        if (!strcmp(keys[table[slot] - 1], key)) { values[table[slot] - 1] = value; return; }
        slot = (slot + 1) & (Buckets - 1);
    }
    keys[count] = key;
    values[count] = value;
    table[slot] = (unsigned short)(++count);
}

void UseFont(const lv_font_t *wanted)
{
    font = wanted;
    lv_display_t *disp = lv_display_get_default();
    if (!disp) return;
    // 0146 boot speed: the theme already uses this font (English at boot): restyling
    // every object (lv_obj_report_style_change) cost ~390 ms and changes nothing.
    // 開機加速：字型沒變就不重套整個主題。
    lv_obj_t *active = lv_display_get_screen_active(disp);
    if (active && lv_display_get_theme(disp) &&
        lv_theme_get_font_normal(active) == (wanted ? wanted : LV_FONT_DEFAULT)) return;
    // Theme font for every LVGL app; the built-in Montserrat 14 when no language font.
    lv_obj_t *screen = lv_display_get_screen_active(disp);
    lv_theme_t *theme = lv_theme_default_init(disp, lv_theme_get_color_primary(screen),
                                              lv_theme_get_color_secondary(screen),
                                              LV_THEME_DEFAULT_DARK, wanted ? wanted : LV_FONT_DEFAULT);
    lv_display_set_theme(disp, theme);
    lv_obj_report_style_change(nullptr);
}
}

extern "C" int xdos_lang_load(const char *wanted)
{
    if (CMultiCoreSupport::ThisCore() != 0) return -1;
    char name[16] = "EN";
    if (wanted && *wanted) {
        unsigned n = 0;
        for (; wanted[n] && n < sizeof name - 1; ++n) {
            const char c = wanted[n];
            name[n] = c >= 'a' && c <= 'z' ? char(c - 32) : c;
        }
        name[n] = 0;
    }
    Clear();
    strcpy(code, "EN");
    const lv_font_t *wantedFont = nullptr;
    int result = 0;
    if (strcmp(name, "EN")) {
        char path[64] = "SD:/XDOS/LANG/";
        strcat(path, name);
        strcat(path, ".TXT");
        FIL file;
        if (f_open(&file, path, FA_READ) != FR_OK) {
            strcpy(path, "SD:/XDOS/INBOX/");   // UART / LAN uploads land here
            strcat(path, name);
            strcat(path, ".TXT");
        }
        if (f_open(&file, path, FA_READ) == FR_OK) {
            const unsigned size = f_size(&file) < MaxBytes ? (unsigned)f_size(&file) : MaxBytes;
            text = (char *)malloc(size + 1);
            UINT got = 0;
            if (text && f_read(&file, text, size, &got) == FR_OK) {
                text[got] = 0;
                char *line = text;
                if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
                    line += 3;   // UTF-8 BOM
                while (line && *line) {
                    char *next = strchr(line, '\n');
                    if (next) *next++ = 0;
                    char *eq = strchr(line, '=');
                    char *trimmed = Trim(line);
                    if (eq && *trimmed && *trimmed != '#') {
                        *eq = 0;
                        char *key = Trim(trimmed), *value = Trim(eq + 1);
                        Unescape(value);
                        if (!strcasecmp(key, "FONT")) wantedFont = xdos_lv_font_tc(atoi(value));
                        else if (*key) Add(key, value);
                    }
                    line = next;
                }
            }
            f_close(&file);
            strcpy(code, name);
            result = (int)count;
        } else {
            result = -1;
        }
    }
    // xdos_lv_font_tc() returns Montserrat when the font file is missing: treat as none.
    if (wantedFont == &lv_font_montserrat_16 || wantedFont == &lv_font_montserrat_20) wantedFont = nullptr;
    UseFont(wantedFont);
    ++revision;
    CLogger::Get()->Write("LANG", result < 0 ? LogWarning : LogNotice, "%s: %s, %u keys, font %s",
                          name, result < 0 ? "file missing (English)" : "loaded", count,
                          font ? "loaded" : "built-in");
    return result;
}

extern "C" const char *xdos_lang_code(void) { return code; }
extern "C" const lv_font_t *xdos_lang_font(void) { return font; }
extern "C" unsigned xdos_lang_revision(void) { return revision; }

extern "C" const char *xdos_tr(const char *key, const char *fallback)
{
    if (!key || !count) return fallback;
    unsigned slot = Hash(key) & (Buckets - 1);
    while (table[slot]) {
        const unsigned i = table[slot] - 1u;
        if (!strcmp(keys[i], key)) return values[i];
        slot = (slot + 1) & (Buckets - 1);
    }
    return fallback;
}
