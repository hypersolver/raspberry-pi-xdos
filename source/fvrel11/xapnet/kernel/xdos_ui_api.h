/* XDOS safe UI updates from any core (C14 draft, R27).  Plain C, AAPCS32.
 *
 * LVGL runs only on core 0.  A sketch on a borrowed core must not call lv_* directly.
 * Two ways to update the UI from there, both non-blocking:
 *   1. xdos_ui_post(): queue a function + a copy of its argument block; core 0 runs it
 *      between LVGL frames.  Order is kept per calling core.
 *   2. Convenience setters for the common widgets (label text, bar/slider/arc value,
 *      chart point, LED, object hidden/colour).  They coalesce: only the latest value
 *      per (object, property) is applied, so a fast loop() never floods the queue.
 * Objects are created on core 0 (in setup() of an LVGL sketch, or via xdos_ui_post).
 * (xdos_call_core0() still exists for short synchronous calls; it makes the caller wait.)
 */
#ifndef XDOS_UI_API_H
#define XDOS_UI_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct _lv_obj_t;

/* Queue fn(arg_copy) for core 0.  arg (len <= 64 bytes) is copied.  1 queued, 0 full. */
int xdos_ui_post(void (*fn)(void *arg), const void *arg, unsigned len);

/* Coalescing setters (latest value wins).  text is copied (<= 63 bytes). */
void xdos_ui_label_text(struct _lv_obj_t *label, const char *text);
void xdos_ui_value(struct _lv_obj_t *obj, int32_t value);          /* bar, slider, arc */
void xdos_ui_chart_next(struct _lv_obj_t *chart, unsigned series, int32_t value);
void xdos_ui_hidden(struct _lv_obj_t *obj, int hidden);
void xdos_ui_bg_color(struct _lv_obj_t *obj, uint32_t rgb);         /* 0xRRGGBB */

/* Drop every queued update for objects of the calling app (before deleting them). */
void xdos_ui_flush_app(void);

#ifdef __cplusplus
}
#endif
#endif
