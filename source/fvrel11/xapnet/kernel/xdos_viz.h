// XdosViz: music visualizer for XDOS players (user 2026-11-23 23:36: EQ 長條、迷幻色彩、
// 隨機封面). Header-only, for XAPP modules and Arduino sketches.
//  - EQ bars from the kernel spectrum (xdos_audio_spectrum), hues cycling over time;
//  - a background whose gradient slowly shifts hue ("psychedelic");
//  - a generated cover: a plasma pattern + rings whose shapes and palette come from a
//    seed (the song or station name), so the same song always gets the same cover.
//    It is drawn by code on the Pi, no AI model and no network needed.
// LVGL calls only from the app's LVGL context; the timer runs in lv_timer_handler.
#pragma once
#include <lvgl.h>
#include <stdint.h>
#include <string.h>

extern "C" int xdos_audio_spectrum(unsigned char *out, int count);
extern "C" int xdos_audio_owner(void);                 // 0192: app slot that started the sound
extern "C" int xdos_v2_slot_of(const void *address);

struct XdosViz {
    static constexpr int Bars = 24, CoverSide = 160;
    lv_obj_t *panel = nullptr, *cover = nullptr, *bars[Bars] = {};
    uint16_t *pixels = nullptr;
    lv_timer_t *timer = nullptr;
    unsigned hue = 0;
    int barArea = 0;
};

inline uint16_t XdosVizHsv(unsigned h, unsigned s, unsigned v)   // h 0..359, s/v 0..255 -> RGB565
{
    h %= 360;
    const unsigned region = h / 60, rem = (h % 60) * 255 / 60;
    const unsigned p = v * (255 - s) / 255, q = v * (255 - s * rem / 255) / 255,
                   t = v * (255 - s * (255 - rem) / 255) / 255;
    unsigned r, g, b;
    switch (region) {
    case 0: r = v; g = t; b = p; break;
    case 1: r = q; g = v; b = p; break;
    case 2: r = p; g = v; b = t; break;
    case 3: r = p; g = q; b = v; break;
    case 4: r = t; g = p; b = v; break;
    default: r = v; g = p; b = q; break;
    }
    return uint16_t((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

inline lv_color_t XdosVizColor(unsigned h, unsigned s, unsigned v)
{
    const uint16_t c = XdosVizHsv(h, s, v);
    return lv_color_make(uint8_t((c >> 11) << 3), uint8_t(((c >> 5) & 63) << 2), uint8_t((c & 31) << 3));
}

// Random cover from a seed text (FNV-1a hash -> xorshift parameters).
inline void XdosVizCover(XdosViz &viz, const char *seedText)
{
    if (!viz.pixels || !viz.cover) return;
    uint32_t h = 2166136261u;
    for (const char *p = seedText ? seedText : ""; *p; ++p) h = (h ^ uint8_t(*p)) * 16777619u;
    auto next = [&h]() { h ^= h << 13; h ^= h >> 17; h ^= h << 5; return h; };
    const int fx = 2 + int(next() % 7), fy = 2 + int(next() % 7), fd = 3 + int(next() % 9);
    const int px = int(next() % 360), py = int(next() % 360), pd = int(next() % 360);
    const unsigned baseHue = next() % 360, spread = 90 + next() % 270;
    const int cx = int(next() % XdosViz::CoverSide), cy = int(next() % XdosViz::CoverSide);
    const int rings = 2 + int(next() % 5);
    const int n = XdosViz::CoverSide;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int dx = x - cx, dy = y - cy;
            int dist = 0;   // integer sqrt
            for (int r2 = dx * dx + dy * dy; (dist + 1) * (dist + 1) <= r2;) ++dist;
            const int v = lv_trigo_sin(int16_t((x * fx * 360 / n + px) % 360)) +
                          lv_trigo_sin(int16_t((y * fy * 360 / n + py) % 360)) +
                          lv_trigo_sin(int16_t(((x + y) * fx * 180 / n + pd) % 360)) +
                          lv_trigo_sin(int16_t((dist * fd * 360 / n) % 360));   // -131068..131068
            unsigned hueAt = baseHue + unsigned((v + 131072) * int(spread) / 262144);
            unsigned bright = 150 + unsigned((v + 131072) * 105 / 262144);
            if ((dist * rings / (n / 2)) % 2 == 0 && dist < n / 2) hueAt += 180;   // rings
            viz.pixels[y * n + x] = XdosVizHsv(hueAt, 230, bright);
        }
    }
    lv_obj_invalidate(viz.cover);
}

inline void XdosVizTick(lv_timer_t *t)
{
    auto &viz = *static_cast<XdosViz *>(lv_timer_get_user_data(t));
    unsigned char level[XdosViz::Bars];
    int active = xdos_audio_spectrum(level, XdosViz::Bars);
    // 0192: only the app that plays the sound animates; other visualizers rest.
    if (xdos_audio_owner() != xdos_v2_slot_of(reinterpret_cast<const void *>(&XdosVizTick))) {
        active = 0;
        memset(level, 0, sizeof level);
    }
    viz.hue = (viz.hue + (active ? 3 : 1)) % 360;
    lv_obj_set_style_bg_color(viz.panel, XdosVizColor(viz.hue, 200, 60), 0);
    lv_obj_set_style_bg_grad_color(viz.panel, XdosVizColor(viz.hue + 140, 220, 120), 0);
    for (int i = 0; i < XdosViz::Bars; ++i) {
        const int height = 4 + level[i] * (viz.barArea - 4) / 255;
        lv_obj_set_height(viz.bars[i], height);
        lv_obj_set_y(viz.bars[i], viz.barArea - height);
        lv_obj_set_style_bg_color(viz.bars[i], XdosVizColor(viz.hue + i * 15, 255, 255), 0);
    }
}

// Builds the visualizer inside `parent` at (x, y), size w x h: cover on the left, bars on
// the right. Returns false when memory is short (then nothing is shown).
inline bool XdosVizCreate(XdosViz &viz, lv_obj_t *parent, int x, int y, int w, int h)
{
    viz.pixels = static_cast<uint16_t *>(lv_malloc(XdosViz::CoverSide * XdosViz::CoverSide * 2));
    if (!viz.pixels) return false;
    memset(viz.pixels, 0, XdosViz::CoverSide * XdosViz::CoverSide * 2);
    viz.panel = lv_obj_create(parent);
    lv_obj_remove_style_all(viz.panel);
    lv_obj_set_pos(viz.panel, x, y);
    lv_obj_set_size(viz.panel, w, h);
    lv_obj_set_style_bg_opa(viz.panel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_grad_dir(viz.panel, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_radius(viz.panel, 8, 0);
    lv_obj_remove_flag(viz.panel, LV_OBJ_FLAG_SCROLLABLE);
    viz.cover = lv_canvas_create(viz.panel);
    lv_canvas_set_buffer(viz.cover, viz.pixels, XdosViz::CoverSide, XdosViz::CoverSide, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(viz.cover, 8, (h - XdosViz::CoverSide) / 2);
    const int left = XdosViz::CoverSide + 20, area = w - left - 8;
    viz.barArea = h - 16;
    auto *box = lv_obj_create(viz.panel);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, left, 8);
    lv_obj_set_size(box, area, viz.barArea);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    const int step = area / XdosViz::Bars, barW = step > 4 ? step - 3 : 2;
    for (int i = 0; i < XdosViz::Bars; ++i) {
        viz.bars[i] = lv_obj_create(box);
        lv_obj_remove_style_all(viz.bars[i]);
        lv_obj_set_style_bg_opa(viz.bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(viz.bars[i], 3, 0);
        lv_obj_set_size(viz.bars[i], barW, 4);
        lv_obj_set_pos(viz.bars[i], i * step, viz.barArea - 4);
    }
    viz.timer = lv_timer_create(XdosVizTick, 40, &viz);
    XdosVizCover(viz, "XDOS");
    return true;
}

inline void XdosVizDestroy(XdosViz &viz)   // before the window goes away
{
    if (viz.timer) lv_timer_delete(viz.timer);
    viz.timer = nullptr;
    if (viz.panel) lv_obj_delete(viz.panel);
    viz.panel = viz.cover = nullptr;
    if (viz.pixels) lv_free(viz.pixels);
    viz.pixels = nullptr;
}
