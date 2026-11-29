// XDOS Wi-Fi settings (user 2026-11-24 "增加WIFI 設定XAPP 可以讀寫WIFI.CNF 修改設定以後重啟WIFI 進行連線").
// XDOS Wi-Fi 設定：讀寫 SD:/wpa_supplicant.conf（與 INBOX/WIFI.CNF 同格式），儲存後重新啟動以重新連線。
//
// The onboard Wi-Fi (BCM43455, WPA2-PSK) is brought up once at boot by the kernel, and only
// when no Ethernet link is found. Circle's WPA supplicant cannot be restarted at run time,
// so "Save & reconnect" writes the file and restarts XDOS (about 10 s).
// 內建 Wi-Fi 只在開機時、沒有網路線連線時啟動；Circle 的 WPA supplicant 無法在執行中重啟，
// 所以「儲存並重新連線」會寫檔後重新啟動 XDOS（約 10 秒）。
#include <Arduino.h>
#include <lvgl.h>
#include <fatfs/ff.h>
#include <string.h>
#include <stdio.h>
#include "xdos_net_api.h"
#include "xdos_wifi_api.h"

extern "C" int xdos_net_mode(void);          // 0 none, 1 Ethernet, 2 Wi-Fi (kernel)
extern "C" void reboot(void);
extern "C" int xdos_wifi_reconnect(void);    // 0072: reload settings and reconnect, no restart
extern "C" const lv_font_t *xdos_lv_font_tc(int px);   // Noto Sans TC (SSIDs may be Chinese)                 // Circle: restart through the watchdog

namespace {
const char *const ConfPath = "SD:/wpa_supplicant.conf";
const char *const InboxConf = "SD:/XDOS/INBOX/WIFI.CNF";   // installed at boot; would overwrite ours

lv_obj_t *ssidBox, *pskBox, *countryBox, *statusLabel, *keyboard, *showCheck, *netList, *scanLabel;
int lastScanState = -100;
constexpr int ShownNets = 16;      // strongest kept in the list
constexpr int VisibleRows = 8;     // rows visible without scrolling
constexpr int RowHeight = 60;
unsigned lastRevision = ~0u;
lv_obj_t *headTitle;         // "Wi-Fi Networks (n)"
char savedSsid[33];          // SSID in SD:/wpa_supplicant.conf (the one XDOS connects to)
bool lastConnected;
bool Connected(const char *ssid);   // below
XdosWifiNet found[XDOS_WIFI_MAX_NETS];
lv_timer_t *uiTimer, *restartTimer;

// Value of key="..." (or key=value) in a wpa_supplicant.conf text. / 取出 key="..." 的值。
bool Field(const char *text, const char *key, char *out, unsigned size)
{
    const unsigned n = strlen(key);
    for (const char *line = text; line && *line; ) {
        while (*line == ' ' || *line == '\t') ++line;
        if (*line != '#' && !strncmp(line, key, n) && line[n] == '=') {
            const char *v = line + n + 1;
            const bool quoted = *v == '"';
            if (quoted) ++v;
            unsigned i = 0;
            while (*v && *v != '\n' && *v != '\r' && !(quoted && *v == '"') && i + 1 < size) out[i++] = *v++;
            if (!quoted) while (i && (out[i - 1] == ' ' || out[i - 1] == '\t')) --i;
            out[i] = 0;
            return true;
        }
        line = strchr(line, '\n');
        if (line) ++line;
    }
    return false;
}

// Wi-Fi standard key storage (IEEE 802.11i, user 2026-11-24 "使用Wi-Fi 標準做法加密"):
// the password is never written; the file holds the 256-bit PMK
// PBKDF2-HMAC-SHA1(password, SSID, 4096, 32) as psk=<64 hex>, which wpa_supplicant uses
// directly. / 不存密碼原文，只存 Wi-Fi 標準的 PMK（psk=64 位十六進位）。
struct Sha1 { uint32_t h[5]; uint8_t block[64]; uint64_t bytes; unsigned used; };
uint32_t Rol(uint32_t x, int n) { return x << n | x >> (32 - n); }
void Sha1Block(Sha1 &c, const uint8_t *b)
{
    uint32_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = uint32_t(b[4*i]) << 24 | uint32_t(b[4*i+1]) << 16 | uint32_t(b[4*i+2]) << 8 | b[4*i+3];
    for (int i = 16; i < 80; ++i) w[i] = Rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = c.h[0], bb = c.h[1], cc = c.h[2], d = c.h[3], e = c.h[4];
    for (int i = 0; i < 80; ++i) {
        const uint32_t f = i < 20 ? (bb & cc) | (~bb & d) : i < 40 ? bb ^ cc ^ d : i < 60 ? (bb & cc) | (bb & d) | (cc & d) : bb ^ cc ^ d;
        const uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
        const uint32_t t = Rol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = Rol(bb, 30); bb = a; a = t;
    }
    c.h[0] += a; c.h[1] += bb; c.h[2] += cc; c.h[3] += d; c.h[4] += e;
}
void Sha1Init(Sha1 &c) { c = {{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}, {}, 0, 0}; }
void Sha1Add(Sha1 &c, const uint8_t *p, unsigned n)
{
    c.bytes += n;
    while (n--) { c.block[c.used++] = *p++; if (c.used == 64) { Sha1Block(c, c.block); c.used = 0; } }
}
void Sha1End(Sha1 &c, uint8_t out[20])
{
    const uint64_t bits = c.bytes * 8;
    const uint8_t pad = 0x80, zero = 0;
    Sha1Add(c, &pad, 1);
    while (c.used != 56) Sha1Add(c, &zero, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) len[i] = uint8_t(bits >> (56 - 8 * i));
    Sha1Add(c, len, 8);
    for (int i = 0; i < 20; ++i) out[i] = uint8_t(c.h[i / 4] >> (24 - 8 * (i % 4)));
}
// HMAC-SHA1 with the key pads prepared once (PBKDF2 runs 8192 of these).
struct Hmac { Sha1 inner, outer; };
void HmacKey(Hmac &h, const uint8_t *key, unsigned len)
{
    uint8_t k[64] = {}, pad[64];
    if (len > 64) { Sha1 c; Sha1Init(c); Sha1Add(c, key, len); Sha1End(c, k); } else memcpy(k, key, len);
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x36;
    Sha1Init(h.inner); Sha1Add(h.inner, pad, 64);
    for (int i = 0; i < 64; ++i) pad[i] = k[i] ^ 0x5C;
    Sha1Init(h.outer); Sha1Add(h.outer, pad, 64);
}
void HmacRun(const Hmac &h, const uint8_t *msg, unsigned len, uint8_t out[20])
{
    Sha1 c = h.inner; Sha1Add(c, msg, len); uint8_t mid[20]; Sha1End(c, mid);
    c = h.outer; Sha1Add(c, mid, 20); Sha1End(c, out);
}
void WpaPmk(const char *pass, const char *ssid, uint8_t pmk[32])
{
    Hmac h;
    HmacKey(h, reinterpret_cast<const uint8_t *>(pass), strlen(pass));
    const unsigned ssidLen = strlen(ssid);
    for (uint32_t block = 1; block <= 2; ++block) {
        uint8_t salt[36], u[20], t[20];
        memcpy(salt, ssid, ssidLen);
        salt[ssidLen] = 0; salt[ssidLen + 1] = 0; salt[ssidLen + 2] = 0; salt[ssidLen + 3] = uint8_t(block);
        HmacRun(h, salt, ssidLen + 4, u);
        memcpy(t, u, 20);
        for (int i = 1; i < 4096; ++i) {
            HmacRun(h, u, 20, u);
            for (int j = 0; j < 20; ++j) t[j] ^= u[j];
        }
        memcpy(pmk + (block - 1) * 20, t, block == 1 ? 20 : 12);
    }
}
bool IsHexKey(const char *s)
{
    if (strlen(s) != 64) return false;
    for (; *s; ++s) if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F'))) return false;
    return true;
}
char savedKey[65];           // psk=<64 hex> from the file (never shown)
char keySsid[33];            // SSID that key belongs to

void Status(const char *text) { lv_label_set_text(statusLabel, text); }

void Load()
{
    static char text[2048];
    FIL f;
    UINT got = 0;
    if (f_open(&f, ConfPath, FA_READ) != FR_OK) {
        Status("No Wi-Fi settings yet (SD:/wpa_supplicant.conf). Enter SSID and password, then Save.");
        lv_textarea_set_text(countryBox, "TW");
        return;
    }
    f_read(&f, text, sizeof text - 1, &got);
    f_close(&f);
    text[got] = 0;
    char value[96];
    lv_textarea_set_text(ssidBox, Field(text, "ssid", value, sizeof value) ? value : "");
    strncpy(savedSsid, lv_textarea_get_text(ssidBox), sizeof savedSsid - 1);
    savedKey[0] = 0;
    if (Field(text, "psk", value, sizeof value)) {
        if (IsHexKey(value)) strcpy(savedKey, value);       // Wi-Fi key (PMK) only
        else {                                             // old file with the password: convert on next Save
            char pmkHex[65]; uint8_t pmk[32];
            WpaPmk(value, lv_textarea_get_text(ssidBox), pmk);
            for (int i = 0; i < 32; ++i) snprintf(pmkHex + 2 * i, 3, "%02x", pmk[i]);
            strcpy(savedKey, pmkHex);
        }
    }
    strncpy(keySsid, lv_textarea_get_text(ssidBox), sizeof keySsid - 1);
    lv_textarea_set_text(pskBox, "");
    lv_textarea_set_placeholder_text(pskBox, savedKey[0] ? "(saved - leave empty to keep)" : "");
    lv_textarea_set_text(countryBox, Field(text, "country", value, sizeof value) ? value : "TW");
    Status("Loaded SD:/wpa_supplicant.conf");
}

bool Printable(const char *s, bool allowEmpty)
{
    if (!*s) return allowEmpty;
    for (; *s; ++s) if ((unsigned char)*s < 0x20 || *s == '"') return false;
    return true;
}

char Upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }

void Restart(lv_timer_t *) { reboot(); }

void Save(lv_event_t *)
{
    const char *ssid = lv_textarea_get_text(ssidBox);
    const char *psk = lv_textarea_get_text(pskBox);
    const char *country = lv_textarea_get_text(countryBox);
    const unsigned pskLen = strlen(psk);
    if (!Printable(ssid, false) || strlen(ssid) > 32) { Status("SSID: 1-32 characters, no quotes."); return; }
    const bool keep = !pskLen && savedKey[0] && !strcmp(ssid, keySsid);   // same network, password unchanged
    if (!keep && (!Printable(psk, false) || pskLen < 8 || pskLen > 63)) {
        Status(pskLen ? "Password: 8-63 characters, no quotes (WPA2-PSK)." : "Enter the password (the saved key belongs to another SSID).");
        return;
    }
    if (strlen(country) != 2) { Status("Country: two letters, e.g. TW."); return; }
    char key[65];
    if (keep) strcpy(key, savedKey);
    else {
        Status("Computing the Wi-Fi key...");
        uint8_t pmk[32];
        WpaPmk(psk, ssid, pmk);
        for (int i = 0; i < 32; ++i) snprintf(key + 2 * i, 3, "%02x", pmk[i]);
    }
    static char text[512];
    snprintf(text, sizeof text,
             "# XDOS Wi-Fi settings (written by Wi-Fi Settings). psk is the WPA2 key\n"
             "# PBKDF2-HMAC-SHA1(password, SSID, 4096); the password itself is not stored.\n"
             "country=%c%c\n\nnetwork={\n\tssid=\"%s\"\n\tpsk=%s\n\tproto=WPA2\n\tkey_mgmt=WPA-PSK\n\tscan_ssid=1\n}\n",
             Upper(country[0]), Upper(country[1]), ssid, key);
    FIL f;
    UINT put = 0;
    const unsigned len = strlen(text);
    if (f_open(&f, ConfPath, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) { Status("Cannot write SD:/wpa_supplicant.conf"); return; }
    const FRESULT w = f_write(&f, text, len, &put);
    const FRESULT c = f_close(&f);
    if (w != FR_OK || c != FR_OK || put != len) { Status("Write failed; settings not changed."); return; }
    f_unlink(InboxConf);   // an older WIFI.CNF in INBOX would replace these at boot
    strcpy(savedKey, key);
    strncpy(keySsid, ssid, sizeof keySsid - 1);
    strncpy(savedSsid, ssid, sizeof savedSsid - 1);   // the AP XDOS now connects to
    lastConnected = !Connected(savedSsid);           // redraw the check mark
    lv_textarea_set_text(pskBox, "");
    // 0072: reconnect without restarting XDOS. / 不重開機，直接重連。
    switch (xdos_wifi_reconnect()) {
    case 0:  Status("Saved. Reconnecting Wi-Fi..."); break;
    case 1:  Status("Saved. XDOS is on the Ethernet cable now; Wi-Fi is used when there is no cable."); break;
    case 2:  Status("Saved. Starting Wi-Fi..."); break;
    case 3:  Status("Saved. The network started on Ethernet (no link); restart XDOS to use Wi-Fi."); break;
    default: Status("Saved, but Wi-Fi could not be restarted now."); break;
    }
    lastScanState = -100;                 // refresh the list (check mark) as the link changes
}

void Forget(lv_event_t *)
{
    const FRESULT r = f_unlink(ConfPath);
    f_unlink(InboxConf);
    if (r != FR_OK && r != FR_NO_FILE) { Status("Cannot delete SD:/wpa_supplicant.conf"); return; }
    lv_textarea_set_text(ssidBox, "");
    lv_textarea_set_text(pskBox, "");
    savedKey[0] = 0;
    lv_textarea_set_placeholder_text(pskBox, "");
    Status("Wi-Fi settings removed: XDOS uses Ethernet only after the next restart.");
}

// One text box has focus at a time: the physical keyboard (XDOS) and the on-screen
// keyboard both type into it. / 一次只有一個輸入框有焦點，實體鍵盤與螢幕鍵盤都輸入到它。
void FocusBox(lv_obj_t *box)
{
    lv_obj_t *const boxes[] = {ssidBox, pskBox, countryBox};
    for (auto *b : boxes)
        if (b != box) lv_obj_remove_state(b, LV_STATE_FOCUSED);
    lv_obj_add_state(box, LV_STATE_FOCUSED);
    lv_keyboard_set_textarea(keyboard, box);
}

void Focus(lv_event_t *e)
{
    FocusBox(static_cast<lv_obj_t *>(lv_event_get_target(e)));
    lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
}

void ShowPassword(lv_event_t *)
{
    lv_textarea_set_password_mode(pskBox, !lv_obj_has_state(showCheck, LV_STATE_CHECKED));
}

lv_obj_t *Box(lv_obj_t *parent, const char *label, int y, unsigned maxLen, unsigned width)
{
    auto *l = lv_label_create(parent);
    lv_label_set_text(l, label);
    lv_obj_set_pos(l, 40, y + 10);
    auto *t = lv_textarea_create(parent);
    lv_textarea_set_one_line(t, true);
    lv_textarea_set_max_length(t, maxLen);
    lv_obj_set_pos(t, 200, y);
    lv_obj_set_width(t, width);
    lv_obj_add_event_cb(t, Focus, LV_EVENT_FOCUSED, nullptr);
    lv_obj_add_event_cb(t, Focus, LV_EVENT_CLICKED, nullptr);
    return t;
}

lv_obj_t *Button(lv_obj_t *parent, const char *text, int x, int y, lv_event_cb_t cb)
{
    auto *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_width(b, 220);
    auto *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    return b;
}

// 0041: networks sorted by average signal (strongest first); click one to use its SSID.
// 依平均接收強度排序（強→弱），點選即填入 SSID。
void Highlight(lv_obj_t *selected)   // the chosen AP stays highlighted / 選中的 AP 保持反白
{
    for (uint32_t k = 0; k < lv_obj_get_child_count(netList); ++k) {
        auto *row = lv_obj_get_child(netList, k);
        if (row == selected) lv_obj_add_state(row, LV_STATE_CHECKED);
        else lv_obj_remove_state(row, LV_STATE_CHECKED);
    }
}

void Pick(lv_event_t *e)
{
    const int i = int(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    Highlight(static_cast<lv_obj_t *>(lv_event_get_current_target(e)));
    lv_textarea_set_text(ssidBox, found[i].ssid);
    FocusBox(pskBox);
    // 0077: networks this chip cannot join say so at once. / 無法連線的網路直接說明。
    if (found[i].secure == XDOS_WIFI_SEC_WPA3)
        Status("WPA3-only network: this Wi-Fi chip supports WPA2-PSK only. Pick another network.");
    else if (found[i].secure == XDOS_WIFI_SEC_EAP)
        Status("Enterprise (802.1X) network: not supported. XDOS supports WPA2-PSK only.");
    else if (found[i].secure == XDOS_WIFI_SEC_WEP)     // 0087: WEP is insecure, never supported
        Status("WEP network: WEP is insecure and not supported. Switch the router to WPA2.");
    else if (found[i].secure == XDOS_WIFI_SEC_OTHER)   // 0086: unknown security
        Status("Unknown security: not supported. XDOS supports WPA2-PSK only.");
    else
        Status(found[i].secure ? "SSID selected. Enter the password, then Save & reconnect."
                               : "SSID selected. Open network: XDOS supports WPA2-PSK only.");
}

// AP list style (user 2026-11-24 picture): rounded card, dark-blue header, rows with the
// SSID, a Wi-Fi icon (dot + two arcs, green = signal level, grey = missing) and dBm.
// AP 列表樣式：圓角卡片、深藍標題列；每列 SSID、Wi-Fi 圖示（綠色表示強度、灰色表示不足）、dBm。
// Functions, not global constants: an XAPP module does not run C++ static initializers,
// so `const lv_color_t X = lv_color_hex(...)` stayed 0 = black (0058 screenshot).
// 用函式而非全域常數：XAPP 模組不執行 C++ 靜態初始化，全域顏色會變成黑色。
lv_color_t Green() { return lv_color_hex(0x22DD22); }
lv_color_t Grey() { return lv_color_hex(0xC3CAD6); }
lv_color_t Navy() { return lv_color_hex(0x10213A); }
lv_color_t Header() { return lv_color_hex(0x0F4777); }
lv_color_t Edge() { return lv_color_hex(0x1E88E5); }
lv_color_t Rule() { return lv_color_hex(0xB3CDE8); }

void IconArc(lv_obj_t *parent, int cx, int cy, int radius, lv_color_t color)
{
    auto *arc = lv_arc_create(parent);
    lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(arc, radius * 2, radius * 2);
    lv_obj_set_pos(arc, cx - radius, cy - radius);
    lv_arc_set_rotation(arc, 0);          // lv_arc angles are relative to its rotation
    lv_arc_set_bg_angles(arc, 225, 315);  // (default 135: the arcs were drawn below-right, off the row)
    lv_obj_set_style_arc_width(arc, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, color, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(arc, 0, 0);
}

// Bars (user 2026-11-24): >= -60 dBm 3, -70..-61 dBm 2, <= -71 dBm (still found) 1,
// no valid RSSI 0. Green = lit, grey = unlit. / 強度格數：≥-60 三格、-70～-61 兩格、≤-71 一格、無效 0 格。
int SignalBars(int rssi)
{
    if (rssi >= 0 || rssi < -110) return 0;   // firmware reports 0 (or nonsense) when unknown
    return rssi >= -60 ? 3 : rssi >= -70 ? 2 : 1;
}

// Padlock on the antenna for networks with a password (user 2026-11-24 "有密碼的WIFI AP
// 應該要在天線圖案上加一個鎖的符號"). LVGL's symbol font has no lock, so it is drawn:
// a rounded body and a half-circle shackle, with a white outline so it reads over the arcs.
// 有密碼的 AP 在天線圖案右下加一個鎖（LVGL 內建符號沒有鎖，用圖形畫）。
void LockIcon(lv_obj_t *row, int x, int y)          // x, y: top-left of the body
{
    const lv_color_t ink = lv_color_hex(0x37474F);
    auto *shackle = lv_arc_create(row);
    lv_obj_remove_style(shackle, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(shackle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(shackle, 14, 14);
    lv_obj_set_pos(shackle, x + 3, y - 8);
    lv_arc_set_rotation(shackle, 0);
    lv_arc_set_bg_angles(shackle, 180, 360);         // upper half
    lv_obj_set_style_arc_width(shackle, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(shackle, ink, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(shackle, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(shackle, 0, 0);
    auto *body = lv_obj_create(row);
    lv_obj_remove_style_all(body);
    lv_obj_remove_flag(body, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(body, 20, 15);
    lv_obj_set_pos(body, x, y);
    lv_obj_set_style_radius(body, 3, 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(body, ink, 0);
    lv_obj_set_style_border_width(body, 2, 0);
    lv_obj_set_style_border_color(body, lv_color_white(), 0);
}

void SignalIcon(lv_obj_t *row, int x, int rssi, bool secure)
{
    const int bars = SignalBars(rssi);
    const int cx = x + 30, cy = 44;                  // dot centre; arcs share it
    IconArc(row, cx, cy, 30, bars >= 3 ? Green() : Grey());
    IconArc(row, cx, cy, 19, bars >= 2 ? Green() : Grey());
    auto *dot = lv_obj_create(row);
    lv_obj_remove_style_all(dot);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(dot, 12, 12);
    lv_obj_set_pos(dot, cx - 6, cy - 6);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(dot, bars >= 1 ? Green() : Grey(), 0);
    if (secure) LockIcon(row, cx + 14, cy - 12);     // lower right of the antenna
}

// Connected = XDOS runs on Wi-Fi, has an IP, and the AP is the saved one.
// 已連線：XDOS 走 Wi-Fi、已取得 IP，且是設定檔中的 AP。
bool Connected(const char *ssid)
{
    return savedSsid[0] && xdos_net_mode() == 2 && xdos_net_ready() && !strcmp(ssid, savedSsid);
}

void ShowResults()
{
    const int32_t scrollY = lv_obj_get_scroll_y(netList);   // keep the place while re-sorting
    lv_obj_clean(netList);
    lv_obj_update_layout(netList);   // sizes are valid even when called from setup()
    // 0058 (user 2026-11-24): keep the 16 strongest; the connected AP goes first (even if
    // it is not among them). 8 rows are visible, the rest scroll.
    // 依強度保留前 16 個；已連線的 AP 放第一個；一次顯示 8 個，其餘捲動。
    int n = xdos_wifi_scan_results(found, XDOS_WIFI_MAX_NETS);
    for (int i = 0; i < n; ++i)
        if (Connected(found[i].ssid)) {
            const XdosWifiNet c = found[i];
            memmove(found + 1, found, i * sizeof *found);
            found[0] = c;
            break;
        }
    if (n > ShownNets) n = ShownNets;
    const int width = lv_obj_get_content_width(netList);
    for (int i = 0; i < n; ++i) {
        auto *row = lv_obj_create(netList);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, width, RowHeight);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        // Separator on top of every row but the first: no line under the last name,
        // also not under the bottom row while the list is scrolled. / 最後一個名稱下面不畫橫線。
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(row, i ? 2 : 0, 0);
        lv_obj_set_style_border_color(row, Rule(), 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xE3EEF9), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(row, lv_color_hex(0xBFDBFA), LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_CHECKED);
        lv_obj_set_style_radius(row, 10, 0);
        if (!strcmp(found[i].ssid, lv_textarea_get_text(ssidBox))) lv_obj_add_state(row, LV_STATE_CHECKED);
        lv_obj_add_event_cb(row, Pick, LV_EVENT_CLICKED, reinterpret_cast<void *>(intptr_t(i)));
        auto *name = lv_label_create(row);
        lv_obj_set_style_text_font(name, xdos_lv_font_tc(20), 0);
        lv_obj_set_style_text_color(name, Navy(), 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(name, LV_SIZE_CONTENT);
        lv_obj_set_style_max_width(name, width / 2 - 96, 0);
        char title[48];
        // 0077: mark networks XDOS cannot join (grey name + tag). / 無法連線的網路：灰字＋標註。
        const bool cannot = found[i].secure == XDOS_WIFI_SEC_WPA3 || found[i].secure == XDOS_WIFI_SEC_EAP ||
                            found[i].secure == XDOS_WIFI_SEC_OTHER || found[i].secure == XDOS_WIFI_SEC_WEP;
        snprintf(title, sizeof title, "%s%s", found[i].ssid,
                 found[i].secure == XDOS_WIFI_SEC_WPA3 ? "  (WPA3)" :
                 found[i].secure == XDOS_WIFI_SEC_EAP ? "  (802.1X)" :
                 found[i].secure == XDOS_WIFI_SEC_WEP ? "  (WEP)" :
                 found[i].secure == XDOS_WIFI_SEC_OTHER ? "  (unsupported)" :
                 found[i].secure ? "" : "  (open)");
        lv_label_set_text(name, title);
        if (cannot) lv_obj_set_style_text_color(name, lv_color_hex(0x8A95A5), 0);
        // Check mark in front of the connected AP's SSID (user 2026-11-24 "有連線到的WIFI AP
        // 要在SSID前面加一個打勾勾符號"); the names of the other rows stay in one column.
        // 已連線的 AP：SSID 前面加打勾，其他列的名稱仍對齊同一欄。
        if (Connected(found[i].ssid)) {
            auto *tick = lv_label_create(row);
            lv_obj_set_style_text_color(tick, lv_color_hex(0x18B318), 0);
            lv_label_set_text(tick, LV_SYMBOL_OK);
            lv_obj_align(tick, LV_ALIGN_LEFT_MID, 14, 0);
        }
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 46, 0);
        SignalIcon(row, width / 2 + 10, found[i].rssi, found[i].secure);
        auto *level = lv_label_create(row);
        lv_obj_set_style_text_font(level, xdos_lv_font_tc(20), 0);
        lv_obj_set_style_text_color(level, Navy(), 0);
        char dbm[16];
        if (SignalBars(found[i].rssi)) snprintf(dbm, sizeof dbm, "%d dBm", found[i].rssi);
        else snprintf(dbm, sizeof dbm, "-- dBm");
        lv_label_set_text(level, dbm);
        lv_obj_align(level, LV_ALIGN_RIGHT_MID, -20, 0);
    }
    lv_obj_update_layout(netList);
    lv_obj_scroll_to_y(netList, scrollY, LV_ANIM_OFF);
    char head[40];
    snprintf(head, sizeof head, "Wi-Fi Networks (%d)", n);   // AP count in the header
    lv_label_set_text(headTitle, head);
    char text[80];
    const int st = xdos_wifi_scan_state();
    if (st == 1) snprintf(text, sizeof text, "Scanning... %d found so far (sorted by average signal)", n);
    else snprintf(text, sizeof text, "%d strongest networks (average of 3 scans), connected first", n);
    lv_label_set_text(scanLabel, n || st == 1 ? text : "No networks found");
}

void Scan(lv_event_t *)
{
    const int r = xdos_wifi_scan_start();
    lv_label_set_text(scanLabel, r == 0 ? "Scanning (about 10 s)..." :
                      r == XDOS_WIFI_EBUSY ? "Scanning (about 10 s)..." :
                      r == XDOS_WIFI_ENOTSUP ? "This XDOS kernel has no Wi-Fi" : "Wi-Fi chip not available");
}

void ScanTick()
{
    const unsigned revision = xdos_wifi_scan_revision();   // 0057: new results -> redraw, re-sort
    if (revision != lastRevision) { lastRevision = revision; ShowResults(); }
    const int st = xdos_wifi_scan_state();
    if (st == lastScanState) return;
    lastScanState = st;
    if (st == 2) ShowResults();
    else if (st == 1 && !xdos_wifi_scan_results(found, 1)) lv_label_set_text(scanLabel, "Scanning...");
    else if (st == XDOS_WIFI_STARTING) lv_label_set_text(scanLabel, "Starting the Wi-Fi chip (about 30 s, first scan only)...");
    else if (st == XDOS_WIFI_ENOFW) lv_label_set_text(scanLabel, "Wi-Fi chip did not start (firmware in SD:/firmware/?)");
}

lv_obj_t *linkLabel;
void UiTick(lv_timer_t *)
{
    ScanTick();
    const bool connected = Connected(savedSsid);       // redraw the check mark when it changes
    if (connected != lastConnected) {
        lastConnected = connected;
        if (xdos_wifi_scan_state() == 2) ShowResults();
    }
    const int mode = xdos_net_mode();
    char text[96];
    if (xdos_net_ready()) {
        uint8_t ip[4];
        xdos_net_local_ip(ip);
        snprintf(text, sizeof text, "Now: %s  %u.%u.%u.%u", mode == 2 ? "Wi-Fi" : "Ethernet", ip[0], ip[1], ip[2], ip[3]);
    } else {
        snprintf(text, sizeof text, "Now: %s, no IP address yet", mode == 2 ? "Wi-Fi (connecting)" : mode == 1 ? "Ethernet" : "network starting");
    }
    lv_label_set_text(linkLabel, text);
}
}

void setup()
{
    auto *screen = lv_screen_active();
    auto *title = lv_label_create(screen);
    lv_label_set_text(title, "Wi-Fi Settings (onboard Wi-Fi, WPA2-PSK)");
    lv_obj_set_pos(title, 40, 20);
    linkLabel = lv_label_create(screen);
    lv_obj_set_pos(linkLabel, 40, 50);
    ssidBox = Box(screen, "SSID", 90, 32, 420);
    pskBox = Box(screen, "Password", 150, 63, 420);
    lv_textarea_set_password_mode(pskBox, true);
    lv_obj_add_event_cb(ssidBox, [](lv_event_t *) { FocusBox(pskBox); }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(pskBox, Save, LV_EVENT_READY, nullptr);   // Enter = Save & reconnect
    showCheck = lv_checkbox_create(screen);
    lv_checkbox_set_text(showCheck, "Show");
    lv_obj_set_pos(showCheck, 640, 160);
    lv_obj_add_event_cb(showCheck, ShowPassword, LV_EVENT_VALUE_CHANGED, nullptr);
    countryBox = Box(screen, "Country", 210, 2, 80);
    Button(screen, "Save & reconnect", 200, 270, Save);
    Button(screen, "Reload", 440, 270, [](lv_event_t *) { Load(); });
    Button(screen, "Forget Wi-Fi", 680, 270, Forget);
    statusLabel = lv_label_create(screen);
    lv_obj_set_pos(statusLabel, 40, 330);
    lv_obj_set_width(statusLabel, 880);
    lv_label_set_long_mode(statusLabel, LV_LABEL_LONG_WRAP);
    auto *note = lv_label_create(screen);
    lv_obj_set_pos(note, 40, 380);
    lv_obj_set_width(note, 880);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    lv_label_set_text(note, "Ethernet first: XDOS uses Wi-Fi only when no cable is connected at boot. "
                            "Plugging in a cable disconnects Wi-Fi and restarts XDOS on Ethernet. "
                            "Saving restarts XDOS so the new settings take effect.");
    const int listX = lv_obj_get_width(screen) >= 1600 ? 960 : 700;   // 1080p / 720p
    const int listW = lv_obj_get_width(screen) - listX - 40;
    const int cardTop = 66;                              // 50 px below BACK TO DESKTOP
    const int listH = lv_obj_get_height(screen) >= 1000 ? VisibleRows * RowHeight : 4 * RowHeight;   // 1080p: 8 rows
    const int cardH = 64 + listH + 6;
    auto *card = lv_obj_create(screen);                  // rounded card with header
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(card, listX, cardTop);
    lv_obj_set_size(card, listW, cardH);
    lv_obj_set_style_radius(card, 28, 0);
    lv_obj_set_style_border_width(card, 3, 0);
    lv_obj_set_style_border_color(card, Edge(), 0);
    lv_obj_set_style_bg_color(card, lv_color_white(), 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    auto *head = lv_obj_create(card);
    lv_obj_remove_style_all(head);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(head, lv_pct(100), 64);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(head, Header(), 0);
    auto *headIcon = lv_label_create(head);
    lv_obj_set_style_text_color(headIcon, lv_color_white(), 0);
    lv_label_set_text(headIcon, LV_SYMBOL_WIFI);
    lv_obj_align(headIcon, LV_ALIGN_LEFT_MID, 24, 0);
    headTitle = lv_label_create(head);
    lv_obj_set_style_text_color(headTitle, lv_color_white(), 0);
    lv_obj_set_style_text_font(headTitle, xdos_lv_font_tc(20), 0);
    lv_label_set_text(headTitle, "Wi-Fi Networks");
    lv_obj_align(headTitle, LV_ALIGN_LEFT_MID, 60, 0);
    auto *scanButton = lv_button_create(head);
    lv_obj_set_size(scanButton, 110, 44);
    lv_obj_align(scanButton, LV_ALIGN_RIGHT_MID, -16, 0);
    auto *scanText = lv_label_create(scanButton);
    lv_label_set_text(scanText, LV_SYMBOL_REFRESH " Scan");
    lv_obj_center(scanText);
    lv_obj_add_event_cb(scanButton, Scan, LV_EVENT_CLICKED, nullptr);
    netList = lv_obj_create(card);                       // scrolling rows
    lv_obj_remove_style_all(netList);
    lv_obj_set_pos(netList, 0, 64);
    lv_obj_set_size(netList, listW - 6, listH);
    lv_obj_set_style_pad_hor(netList, 12, 0);
    lv_obj_set_flex_flow(netList, LV_FLEX_FLOW_COLUMN);
    // 0098 (user 2026-11-25 "WIFI AP超過8 視窗要有卷軸"): remove_style_all() also removed the
    // scrollbar style, so the bar was invisible. Show a styled bar whenever the list scrolls.
    // 超過 8 個 AP 時顯示捲軸（原本樣式被清掉，捲軸看不到）。
    lv_obj_set_scrollbar_mode(netList, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_scroll_dir(netList, LV_DIR_VER);   // 0100: up/down only / 只上下捲動
    lv_obj_set_style_width(netList, 10, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(netList, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(netList, lv_color_hex(0x4F7FB8), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(netList, LV_OPA_80, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(netList, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_ver(netList, 6, LV_PART_SCROLLBAR);
    scanLabel = lv_label_create(screen);
    lv_obj_set_pos(scanLabel, listX + 10, cardTop + cardH + 8);
    lv_obj_set_width(scanLabel, listW);
    lv_label_set_text(scanLabel, "");
    // Keyboard area in a rounded frame (user 2026-11-24). / 下方鍵盤區以圓角方框框起。
    auto *frame = lv_obj_create(screen);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    const int frameW = lv_obj_get_width(screen) - 80;
    const int frameH = lv_obj_get_height(screen) >= 1000 ? 380 : 260;
    lv_obj_set_size(frame, frameW, frameH);
    lv_obj_align(frame, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_set_style_radius(frame, 18, 0);
    lv_obj_set_style_border_width(frame, 2, 0);
    lv_obj_set_style_border_color(frame, lv_color_hex(0x5A7FA0), 0);
    lv_obj_set_style_pad_all(frame, 12, 0);
    keyboard = lv_keyboard_create(frame);
    lv_obj_set_size(keyboard, lv_pct(100), lv_pct(100));
    lv_obj_center(keyboard);
    Load();
    FocusBox(*lv_textarea_get_text(ssidBox) ? pskBox : ssidBox);
    uiTimer = lv_timer_create(UiTick, 500, nullptr);
    if (xdos_wifi_scan_state() == 2) ShowResults();   // keep the last list
    else Scan(nullptr);                                // scan on open
    UiTick(nullptr);
}

void loop() {}   // UI runs on LVGL timers; nothing to poll

extern "C" void xdos_stop_wifi()   // BACK TO DESKTOP / 返回桌面時清理
{
    if (uiTimer) lv_timer_delete(uiTimer);
    if (restartTimer) lv_timer_delete(restartTimer);
    uiTimer = restartTimer = nullptr;
    lastScanState = -100;
    lastRevision = ~0u;
}
extern "C" void xdos_sketch_stop() { xdos_stop_wifi(); }
