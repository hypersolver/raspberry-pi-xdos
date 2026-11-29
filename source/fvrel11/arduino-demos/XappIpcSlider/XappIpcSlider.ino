// IPC Slider - XdosIPC example (0122). Sets the blink rate of the LED Blink app and shows
// its LED, using messages between two Arduino XAPPs. Open both apps from the desktop.
// XdosIPC 範例：用訊息設定 LED Blink 的閃爍速度，並顯示它的 LED 狀態。兩個 APP 都要開。
#include <Arduino.h>
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include <XdosIPC.h>

extern "C" lv_obj_t *xdos_sketch_screen();  // window content area / 視窗內容區

static lv_obj_t *slider, *rateLabel, *led, *status;
static unsigned long lastSeen;  // millis() of the last "led" message / 最後收到 LED 訊息的時間
static bool connected;

static void sendRate()
{
    char text[16];
    snprintf(text, sizeof text, "rate %d", (int)lv_slider_get_value(slider));
    const bool ok = IPC.send("LED Blink", text);  // to the app registered as "LED Blink"
    lv_label_set_text(status, ok ? "Sent to LED Blink" : "LED Blink is not open");
}

static void sliderChanged(lv_event_t *)
{
    char text[32];
    snprintf(text, sizeof text, "Blink rate: %d ms", (int)lv_slider_get_value(slider));
    lv_label_set_text(rateLabel, text);
}

static void sliderReleased(lv_event_t *) { sendRate(); }

static void onMessage(const char *from, const uint8_t *data, size_t)
{
    const char *text = reinterpret_cast<const char *>(data);
    if (!strncmp(text, "led ", 4)) {  // "led 1" / "led 0" from LED Blink
        if (text[4] == '1') lv_led_on(led); else lv_led_off(led);
        lastSeen = millis();
        if (!connected) {
            connected = true;
            char line[48];
            snprintf(line, sizeof line, "Connected to %s", from);
            lv_label_set_text(status, line);
        }
    }
}

void setup()
{
    lv_obj_t *screen = xdos_sketch_screen();
    rateLabel = lv_label_create(screen);
    lv_label_set_text(rateLabel, "Blink rate: 500 ms");
    lv_obj_align(rateLabel, LV_ALIGN_TOP_LEFT, 16, 16);
    led = lv_led_create(screen);  // mirrors LED Blink / 顯示 LED Blink 的燈
    lv_obj_set_size(led, 32, 32);
    lv_led_set_color(led, lv_color_hex(0x30C040));
    lv_led_off(led);
    lv_obj_align(led, LV_ALIGN_TOP_RIGHT, -20, 10);
    slider = lv_slider_create(screen);
    lv_slider_set_range(slider, 50, 1000);
    lv_slider_set_value(slider, 500, LV_ANIM_OFF);
    lv_obj_set_width(slider, 300);
    lv_obj_align(slider, LV_ALIGN_TOP_MID, 0, 70);
    lv_obj_add_event_cb(slider, sliderChanged, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(slider, sliderReleased, LV_EVENT_RELEASED, nullptr);
    status = lv_label_create(screen);
    lv_label_set_text(status, "Open LED Blink, then move the slider");
    lv_obj_align(status, LV_ALIGN_TOP_LEFT, 16, 120);
    IPC.begin("IPC Slider");  // LED Blink sends its LED state to this name
    IPC.onMessage(onMessage);
}

void loop()
{
    IPC.poll();
    if (connected && millis() - lastSeen > 3000) {  // no LED message for 3 s
        connected = false;
        lv_led_off(led);
        lv_label_set_text(status, "LED Blink stopped or closed");
    }
}

extern "C" void xdos_sketch_stop() {}
