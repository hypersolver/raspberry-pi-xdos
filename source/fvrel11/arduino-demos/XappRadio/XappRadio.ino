// XDOS internet radio (Arduino sketch, XAPP V2). User 2026-11-23 23:43/23:44.
// Plays HTTP MP3 internet radio (44.1 kHz) through the XDOS music host, with EQ bars,
// shifting colours and a generated cover per station. A copyright notice is shown:
// this is a feature demo; the music belongs to its authors and the stations.
// 網路電台範例：播放 HTTP MP3 串流，附 EQ 長條、迷幻色彩與每台自動產生的封面，並顯示版權宣告。
#include <Arduino.h>
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "xdos_net_api.h"
#include "xdos_viz.h"

extern "C" int xdos_stream_open(int jack);
extern "C" int xdos_stream_space(void);
extern "C" int xdos_stream_write(const void *data, int bytes);
extern "C" void xdos_stream_close(void);
extern "C" int xdos_stream_output(int jack);   // 0193: switch output, keep the buffer
extern "C" int xdos_stream_status(unsigned *fill, unsigned *underruns);
extern "C" const lv_font_t *xdos_lv_font_tc(int px);
extern "C" lv_obj_t *xdos_sketch_screen();   // 0187: window body (or the screen)
extern "C" int xdos_serial_write(const void *data, unsigned bytes);   // 0183: UART log
static void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void Log(const char *fmt, ...)
{
    char line[240];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    xdos_serial_write("[RADIO] ", 8);
    xdos_serial_write(line, n < 0 ? 0 : n >= int(sizeof line) ? sizeof line - 1 : unsigned(n));
    xdos_serial_write("\r\n", 2);
}

namespace {
struct Station { const char *name; const char *url; };
// SomaFM: listener-supported, non-commercial internet radio (somafm.com). HTTP MP3 128 kbps.
const Station stations[] = {
    {"SomaFM Groove Salad",  "http://ice1.somafm.com/groovesalad-128-mp3"},
    {"SomaFM Drone Zone",    "http://ice1.somafm.com/dronezone-128-mp3"},
    {"SomaFM Secret Agent",  "http://ice1.somafm.com/secretagent-128-mp3"},
    {"SomaFM Deep Space One","http://ice1.somafm.com/deepspaceone-128-mp3"},
    {"SomaFM Lush",          "http://ice1.somafm.com/lush-128-mp3"},
    {"SomaFM Indie Pop Rocks!","http://ice1.somafm.com/indiepop-128-mp3"},
};
constexpr int StationCount = sizeof stations / sizeof stations[0];

const char notice[] =
    "本機為功能展示樣品。音樂著作權屬原著作人與各電台所有，僅供個人收聽，不得公開播放。\n"
    "Feature demo only. Music is copyright of its authors and the stations; "
    "personal listening only, no public performance.";

// Network state machine: runs in loop() (the sketch's core), no LVGL calls there.
enum class Net { Idle, Dns, Connect, Headers, Body, Failed };
volatile Net net = Net::Idle;
volatile int wanted = -1;        // station index requested by the UI, -1 none
volatile bool jackOut;           // 3.5 mm instead of HDMI
volatile bool stopWanted;
volatile int playing = -1;       // station being received
char host[64], path[128];
uint16_t port = 80;
int dnsQuery = -1, tcp = -1;
char header[1024];
unsigned headerLength;
int redirects;
char error[80];
unsigned bodyBytes;   // 0183: MP3 bytes received this session (UART log)
// Timeouts (user 2026-11-24 "錯誤處理與 timeout"): a stalled station must not leave the
// player in "Buffering" forever. Reconnect with 2/4/8/16/30 s back-off, 5 tries.
constexpr unsigned DnsTimeoutMs = 10000, ConnectTimeoutMs = 10000, HeaderTimeoutMs = 10000,
                   DataStallMs = 15000, MaxRetries = 5;
unsigned stateSinceMs, lastDataMs, retryAtMs;
int retries;
const unsigned backoffMs[] = {2000, 4000, 8000, 16000, 30000};

void Enter(Net next) { net = next; stateSinceMs = millis(); }
void Fail(const char *why)
{
    if (why != error) { strncpy(error, why, sizeof error - 1); error[sizeof error - 1] = 0; }
    if (tcp >= 0) xdos_tcp_close(tcp);
    tcp = -1;
    if (playing >= 0 && retries < int(MaxRetries)) {   // try again later
        retryAtMs = millis() + backoffMs[retries++];
    } else {
        retryAtMs = 0;
    }
    net = Net::Failed;
}

lv_obj_t *statusLabel, *picker;
XdosViz viz;
lv_timer_t *uiTimer;

int Number(const char *p)
{
    int v = 0;
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    return v;
}

bool SplitUrl(const char *url)
{
    if (strncmp(url, "http://", 7)) { strcpy(error, "Only http:// streams (no HTTPS yet)."); return false; }
    const char *p = url + 7, *slash = strchr(p, '/'), *colon = strchr(p, ':');
    const char *hostEnd = slash ? slash : p + strlen(p);
    port = 80;
    if (colon && colon < hostEnd) { port = uint16_t(Number(colon + 1)); hostEnd = colon; }
    const unsigned n = unsigned(hostEnd - p);
    if (!n || n >= sizeof host) return false;
    memcpy(host, p, n); host[n] = 0;
    strncpy(path, slash ? slash : "/", sizeof path - 1); path[sizeof path - 1] = 0;
    return true;
}

void CloseConnection()
{
    if (tcp >= 0) xdos_tcp_close(tcp);
    tcp = -1;
}

void StartUrl(const char *url)
{
    CloseConnection();
    if (!SplitUrl(url)) { retries = MaxRetries; Fail(error[0] ? error : "Bad station address."); return; }
    dnsQuery = xdos_dns_start(host);
    if (dnsQuery >= 0) Enter(Net::Dns);
    else Fail("Network not ready.");
}

void PollNetwork()
{
    if (stopWanted) {
        stopWanted = false;
        CloseConnection();
        xdos_stream_close();
        net = Net::Idle;
        playing = -1;
    }
    if (wanted >= 0) {
        const int s = wanted;
        wanted = -1;
        xdos_stream_close();
        playing = s;
        bodyBytes = 0;
        redirects = 0;
        retries = 0;
        error[0] = 0;
        StartUrl(stations[s].url);
    }
    const unsigned now = millis();
    switch (net) {
    case Net::Failed:
        if (retryAtMs && playing >= 0 && int(now - retryAtMs) >= 0) {
            retryAtMs = 0;
            redirects = 0;
            xdos_stream_close();
            StartUrl(stations[playing].url);
        }
        break;
    case Net::Dns: {
        uint8_t ip[4];
        const int r = xdos_dns_poll(dnsQuery, ip);
        if (r < 0) Fail("DNS failed.");
        else if (r == 1) {
            tcp = xdos_tcp_open(ip, port);
            if (tcp >= 0) Enter(Net::Connect); else Fail("No free network handle.");
        } else if (now - stateSinceMs > DnsTimeoutMs) Fail("DNS timeout (10 s).");
        break;
    }
    case Net::Connect: {
        const int st = xdos_tcp_state(tcp);
        if (st == 1) {
            char request[300];
            const int n = snprintf(request, sizeof request,
                "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: XDOS-Radio/1.0\r\nAccept: */*\r\n\r\n", path, host);
            xdos_tcp_send(tcp, request, unsigned(n));
            headerLength = 0;
            Enter(Net::Headers);
        } else if (st < 0) Fail("Connection failed.");
        else if (now - stateSinceMs > ConnectTimeoutMs) Fail("Connect timeout (10 s).");
        break;
    }
    case Net::Headers: {
        char c;
        while (headerLength < sizeof header - 1 && xdos_tcp_recv(tcp, &c, 1) == 1) {
            header[headerLength++] = c;
            header[headerLength] = 0;
            if (headerLength >= 4 && !strcmp(header + headerLength - 4, "\r\n\r\n")) break;
        }
        if (headerLength >= 4 && !strcmp(header + headerLength - 4, "\r\n\r\n")) {
            const char *sp = strchr(header, ' ');
            const int code = sp ? Number(sp + 1) : 0;
            {   // 0183: log the status line and content type to UART
                const char *eol = strchr(header, '\r');
                const char *ct = strstr(header, "\nContent-Type:");
                if (!ct) ct = strstr(header, "\ncontent-type:");
                // The XAPP vsnprintf has no "%.*s": copy the pieces first.
                char status[64], type[64];
                unsigned k = 0;
                for (const char *q = header; *q && *q != '\r' && k < sizeof status - 1; ++q) status[k++] = *q;
                status[k] = 0;
                k = 0;
                if (ct) for (const char *q = ct + 1; *q && *q != '\r' && k < sizeof type - 1; ++q) type[k++] = *q;
                type[k] = 0;
                (void)eol;
                Log("%s:%u%s -> %s | %s", host, unsigned(port), path, status, type);
            }
            if (code >= 300 && code < 400 && redirects < 3) {
                const char *loc = strstr(header, "\nLocation:");
                if (!loc) loc = strstr(header, "\nlocation:");
                if (loc) {
                    char url[200];
                    loc += 10;
                    while (*loc == ' ') ++loc;
                    unsigned n = 0;
                    while (loc[n] && loc[n] != '\r' && loc[n] != '\n' && n < sizeof url - 1) { url[n] = loc[n]; ++n; }
                    url[n] = 0;
                    ++redirects;
                    StartUrl(url);
                    break;
                }
            }
            if (code != 200) { char why[48]; snprintf(why, sizeof why, "Server answered %d.", code); Fail(why); break; }
            if (xdos_stream_open(jackOut ? 1 : 0) < 0) {   // 0195: another app has the sound
                Fail("Sound is in use by another app. Stop it there first.");
                retryAtMs = 0;
                playing = -1;
                break;
            }
            lastDataMs = now;
            Enter(Net::Body);
        } else if (xdos_tcp_state(tcp) < 0 || headerLength >= sizeof header - 1) {
            Fail("Bad server reply.");
        } else if (now - stateSinceMs > HeaderTimeoutMs) {
            Fail("No reply from the station (10 s).");
        }
        break;
    }
    case Net::Body: {
        static unsigned char chunk[4096];
        for (int round = 0; round < 8; ++round) {   // drain the 4 KiB RX ring a few times
            const int space = xdos_stream_space();
            if (space < int(sizeof chunk)) break;   // ring full: let TCP flow control wait
            const int n = xdos_tcp_recv(tcp, chunk, sizeof chunk);
            if (n < 0) { Fail("Station closed the stream."); break; }
            if (!n) break;
            if (!bodyBytes && n >= 8)   // 0188: first body bytes (an MP3 stream starts FF Fx or "ID3")
                Log("body starts %02X %02X %02X %02X %02X %02X %02X %02X (%d bytes)", chunk[0], chunk[1],
                    chunk[2], chunk[3], chunk[4], chunk[5], chunk[6], chunk[7], n);
            const int put = xdos_stream_write(chunk, n);
            if (put != n) Log("stream_write took %d of %d bytes", put, n);
            bodyBytes += unsigned(n);   // 0183
            lastDataMs = now;
            retries = 0;   // data flows again: reset the back-off
        }
        if (net == Net::Body && now - lastDataMs > DataStallMs) Fail("No data for 15 s.");
        break;
    }
    default: break;
    }
}

// UI timer (core 0, LVGL context): status text only.
void UiTick(lv_timer_t *)
{
    unsigned fill = 0, underruns = 0;
    const int st = xdos_stream_status(&fill, &underruns);
    static unsigned lastLog;   // 0183: progress on UART every 2 s while a station is chosen
    if (playing >= 0 && millis() - lastLog >= 2000) {
        lastLog = millis();
        Log("net %d stream %d fill %u KB received %u KB underruns %u jack %d%s%s",
               int(net), st, fill / 1024, bodyBytes / 1024, underruns, jackOut ? 1 : 0,
               error[0] ? " error: " : "", error);
    }
    char text[200];
    const int s = playing;
    if (net == Net::Failed && retryAtMs) snprintf(text, sizeof text, "%s  Retrying (%d/%u) ...", error, retries, MaxRetries);
    else if (net == Net::Failed) snprintf(text, sizeof text, "%s", error);
    else if (s < 0) snprintf(text, sizeof text, "Choose a station, then HDMI or 3.5 MM.");
    else if (net == Net::Dns || net == Net::Connect) snprintf(text, sizeof text, "Connecting to %s ...", stations[s].name);
    else if (st == 1 || net == Net::Headers) snprintf(text, sizeof text, "Buffering %s ... %u KB", stations[s].name, fill / 1024);
    else if (st == 2) snprintf(text, sizeof text, "Playing %s   buffer %u KB%s", stations[s].name, fill / 1024,
                               underruns ? "  (network slow)" : "");
    else if (st < 0) snprintf(text, sizeof text, "Audio could not start (44.1 kHz MP3 only).");
    else snprintf(text, sizeof text, "Stopped.");
    lv_label_set_text(statusLabel, text);
}

void Play(bool jack)
{
    const int s = int(lv_dropdown_get_selected(picker));
    // 0193 (user 23:25): same station already connected -> only switch the output; the
    // connection and the buffered audio stay. / 同一台已連線：只切換輸出，不重新緩衝。
    if (s == playing && net != Net::Idle && net != Net::Failed && xdos_stream_output(jack ? 1 : 0) == 0) {
        jackOut = jack;
        Log("output switched to %s, buffer kept", jack ? "3.5 mm" : "HDMI");
        return;
    }
    jackOut = jack;
    wanted = s;
    XdosVizCover(viz, stations[s].name);   // each station gets its own cover
}

lv_obj_t *Button(lv_obj_t *parent, const char *text, int x, lv_event_cb_t cb)
{
    auto *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, 0);
    lv_obj_set_width(b, 110);
    auto *l = lv_label_create(b);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    return b;
}
}

void setup()  // Build the UI once. / 建立介面。
{
    // 0187: laid out for the 880 x 560 window (also fits a full screen).
    auto *screen = xdos_sketch_screen();
    const int W = lv_obj_get_content_width(screen) > 200 ? lv_obj_get_content_width(screen) : 860;
    const int inner = W - 32;
    lv_obj_set_scrollbar_mode(screen, LV_SCROLLBAR_MODE_AUTO);
    picker = lv_dropdown_create(screen);
    lv_obj_set_pos(picker, 16, 12);
    lv_obj_set_width(picker, inner - 370 > 260 ? inner - 370 : 260);
    char options[512] = "";
    for (int i = 0; i < StationCount; ++i) {
        if (i) strcat(options, "\n");
        strcat(options, stations[i].name);
    }
    lv_dropdown_set_options(picker, options);
    auto *row = lv_obj_create(screen);
    lv_obj_remove_style_all(row);
    lv_obj_set_pos(row, 16 + inner - 350, 12);
    lv_obj_set_size(row, 350, 50);
    Button(row, "HDMI", 0, [](lv_event_t *) { Play(false); });
    Button(row, "3.5 MM", 120, [](lv_event_t *) { Play(true); });
    Button(row, "STOP", 240, [](lv_event_t *) { stopWanted = true; });
    XdosVizCreate(viz, screen, 16, 70, inner, 250);
    statusLabel = lv_label_create(screen);
    lv_obj_set_pos(statusLabel, 16, 334);
    lv_obj_set_width(statusLabel, inner);
    auto *legal = lv_label_create(screen);   // Copyright notice (user requirement). / 版權宣告。
    lv_obj_set_style_text_font(legal, xdos_lv_font_tc(16), 0);
    lv_label_set_long_mode(legal, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(legal, inner);
    lv_obj_set_pos(legal, 16, 368);
    lv_label_set_text(legal, notice);
    auto *source = lv_label_create(screen);
    lv_obj_set_style_text_font(source, xdos_lv_font_tc(16), 0);
    lv_label_set_long_mode(source, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(source, inner);
    lv_obj_set_pos(source, 16, 450);
    lv_label_set_text(source, "Stations: SomaFM (somafm.com), listener-supported internet radio. HTTP MP3 128 kbps.");
    uiTimer = lv_timer_create(UiTick, 250, nullptr);
    UiTick(nullptr);
}

void loop()  // Network polling; audio runs in the XDOS music host. / 網路輪詢；音訊由 XDOS 播放。
{
    PollNetwork();   // 0187: called every 5 ms from an LVGL timer in the window build
}

extern "C" void xdos_stop_radio()   // BACK TO DESKTOP: stop audio, free the visualizer. / 返回桌面時清理。
{
    CloseConnection();
    xdos_stream_close();
    if (uiTimer) lv_timer_delete(uiTimer);
    uiTimer = nullptr;
    XdosVizDestroy(viz);
    net = Net::Idle;
    playing = -1;
}

extern "C" void xdos_sketch_stop() { xdos_stop_radio(); }
