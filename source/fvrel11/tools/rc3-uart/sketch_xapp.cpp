#include "xapp_arduino_lvgl.h"
#include <lvgl.h>

void setup();
void loop();
#ifdef XDOS_BENCHMARK_SKETCH
extern "C" void xdos_stop_official_benchmark();
#endif
#ifdef XDOS_LED_BLINK_SKETCH
extern "C" void xdos_stop_blink();
#endif
#ifdef XDOS_IMAGE_VIEW_SKETCH
extern "C" void xdos_stop_image_view();
#endif
#ifdef XDOS_MEDIA_SKETCH
extern "C" void xdos_media_stop_music();
#endif
#ifdef XDOS_RADIO_SKETCH
extern "C" void xdos_stop_radio();
#endif
#ifdef XDOS_WIFI_SKETCH
extern "C" void xdos_stop_wifi();
#endif
#ifdef XDOS_SETTINGS_SKETCH
extern "C" void xdos_stop_settings();
#endif

#ifdef XDOS_SKETCH_WINDOW
// 0119 (user 2026-11-25 21:29 "Arduino LED XAPP 改視窗版"): the sketch runs in a movable
// V2 window instead of taking the whole screen. setup() builds its UI on
// xdos_sketch_screen() (the window body) and loop() is called from an LVGL timer.
// 草稿改在可移動視窗中執行：setup() 畫在 xdos_sketch_screen()，loop() 由 LVGL 計時器呼叫。
#include <lvgl.h>
#include "xdos_corejobs.h"
namespace {
int sketchSlot = -1;
lv_obj_t *sketchBody;
lv_timer_t *sketchTimer;
void SketchStopRoutine()
{
#ifdef XDOS_LED_BLINK_SKETCH
    xdos_stop_blink();
#endif
#ifdef XDOS_RADIO_SKETCH
    xdos_stop_radio();   // 0187: closing the radio window stops the stream
#endif
}
void SketchClose(void *)
{
    if (sketchTimer) lv_timer_delete(sketchTimer);
    sketchTimer = nullptr;
    SketchStopRoutine();
    sketchBody = nullptr;
    xdos_v2_exit(sketchSlot);   // the runtime deletes the window / 視窗由 runtime 刪除
}
}
extern "C" lv_obj_t *xdos_sketch_screen() { return sketchBody ? sketchBody : lv_screen_active(); }

extern "C" int32_t xapp_entry(const XdosHostApiV1 *base)
{
    if (!base || base->abi_version != XDOS_ABI_VERSION) return -1;
    sketchSlot = xdos_v2_slot_of(reinterpret_cast<const void *>(xapp_entry));
#ifdef XDOS_SKETCH_SINGLE
    // 0195 (user 23:43 "A 在 XAPP 做"): one window only; a second start brings the first
    // to the front and ends at once. / 只允許一個視窗：再開時把原視窗帶到前面。
    if (sketchSlot >= 0 && xdos_v2_single_instance(sketchSlot)) {
        xdos_v2_exit(sketchSlot);
        return 0;
    }
#endif
    sketchBody = sketchSlot >= 0 ? xdos_v2_window(sketchSlot, XDOS_SKETCH_TITLE,
                                                  XDOS_SKETCH_WIDTH, XDOS_SKETCH_HEIGHT) : nullptr;
    if (!sketchBody) return -1;
    setup();
    sketchTimer = lv_timer_create([](lv_timer_t *) { loop(); }, 5, nullptr);
    xdos_v2_register_close(sketchSlot, SketchClose, nullptr);
    return 0;
}
#else
extern "C" lv_obj_t *xdos_sketch_screen() { return lv_screen_active(); }

extern "C" int32_t xapp_entry(const XdosHostApiV1 *base)
{
    if (!base || base->abi_version != XDOS_ABI_VERSION ||
        base->struct_bytes < sizeof(XdosArduinoLvglApi)) return -1;
    const auto *api = reinterpret_cast<const XdosArduinoLvglApi *>(base);
    if (!api->run_sketch) return -1;
#ifdef XDOS_BENCHMARK_SKETCH
    return api->run_sketch(base->context,setup,loop,xdos_stop_official_benchmark,1);
#elif defined(XDOS_LED_BLINK_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_stop_blink,0);
#elif defined(XDOS_IMAGE_VIEW_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_stop_image_view,0);
#elif defined(XDOS_RADIO_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_stop_radio,0);
#elif defined(XDOS_SETTINGS_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_stop_settings,0);
#elif defined(XDOS_WIFI_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_stop_wifi,0);
#elif defined(XDOS_MEDIA_SKETCH)
    return api->run_sketch(base->context,setup,loop,xdos_media_stop_music,0);
#else
    return api->run_sketch(base->context,setup,loop,nullptr,0);
#endif
}
#endif
