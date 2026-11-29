#include <Arduino.h>  // Arduino core types and timing functions. / Arduino 核心型別與計時函式。
#include <lvgl.h>  // LVGL widgets and rendering API supplied by XDOS. / XDOS 提供的 LVGL 元件和繪圖介面。
#include <stdio.h>
#include <XdosIPC.h>  // 0122: messages from other apps (IPC Slider sets the rate). / 接收其他 APP 的訊息。

// 0119: this sketch runs in a window (user 2026-11-25 "Arduino LED XAPP 改視窗版").
// xdos_sketch_screen() is the window's content area (the full screen in a full-screen build).
// 本草稿在視窗中執行；xdos_sketch_screen() 是視窗內容區（全螢幕版則是整個畫面）。
extern "C" lv_obj_t *xdos_sketch_screen();
extern "C" void xdos_arduino_set_act_led(int on);

static lv_obj_t *status;
static lv_obj_t *led;
static lv_obj_t *runLabel;
static unsigned long lastChange;
static bool lit;
static bool running = true;
static unsigned long interval = 500;  // Blink half-period in ms; IPC "rate N" changes it. / 閃爍間隔，可由 IPC 調整。
static lv_obj_t *rateLabel;

static void onMessage(const char *from, const uint8_t *data, size_t)
{
    const char *text = reinterpret_cast<const char *>(data);
    if (!strncmp(text, "rate ", 5)) {  // "rate 200" -> 200 ms
        long ms = 0;
        for (const char *p = text + 5; *p >= '0' && *p <= '9'; ++p) ms = ms * 10 + (*p - '0');
        if (ms < 50) ms = 50;
        if (ms > 2000) ms = 2000;
        interval = (unsigned long)ms;
        char line[64];
        snprintf(line, sizeof line, "Rate: %lu ms (from %s)", interval, from[0] ? from : "?");
        lv_label_set_text(rateLabel, line);
    }
}

static void show(bool on)
{
    lit = on;  // Remember the LED state so the next tick can invert it. / 記住 LED 狀態，供下次切換。
    xdos_arduino_set_act_led(on);  // Set the Pi ACT LED through the XDOS host. / 透過 XDOS 控制 Pi 的 ACT LED。
    IPC.send("IPC Slider", on ? "led 1" : "led 0");  // Tell the slider app (ignored if it is not open). / 通知 Slider。
    if (on) lv_led_on(led); else lv_led_off(led);  // Mirror the LED on screen. / 畫面上的 LED 同步亮滅。
    lv_label_set_text(status, on ? "ACT LED: ON" : "ACT LED: OFF");  // Show the current LED state. / 顯示目前 LED 狀態。
}

static void toggleRun(lv_event_t *)
{
    running = !running;  // Pause or resume blinking. / 暫停或繼續閃爍。
    lv_label_set_text(runLabel, running ? "Pause" : "Run");
    if (!running) show(false);  // Paused: LED off. / 暫停時熄滅。
    lastChange = millis();
}

void setup()  // Run once when the sketch starts. / 草稿啟動時執行一次。
{
    lv_obj_t *screen = xdos_sketch_screen();  // Window content area. / 視窗內容區。
    led = lv_led_create(screen);  // On-screen copy of the ACT LED. / 畫面上的 LED。
    lv_obj_set_size(led, 56, 56);
    lv_led_set_color(led, lv_color_hex(0x30C040));
    lv_obj_align(led, LV_ALIGN_TOP_MID, 0, 24);
    status = lv_label_create(screen);  // LED state text. / LED 狀態文字。
    lv_obj_align(status, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_t *button = lv_button_create(screen);  // Pause / Run button. / 暫停／執行按鈕。
    lv_obj_set_size(button, 120, 40);
    lv_obj_align(button, LV_ALIGN_TOP_MID, 0, 128);
    lv_obj_add_event_cb(button, toggleRun, LV_EVENT_CLICKED, nullptr);
    runLabel = lv_label_create(button);
    lv_label_set_text(runLabel, "Pause");
    lv_obj_center(runLabel);
    rateLabel = lv_label_create(screen);  // Current rate (set by IPC Slider). / 目前間隔。
    lv_label_set_text(rateLabel, "Rate: 500 ms");
    lv_obj_align(rateLabel, LV_ALIGN_TOP_MID, 0, 176);
    IPC.begin("LED Blink");  // Other apps find this one by this name. / 其他 APP 用這個名稱找到本 APP。
    IPC.onMessage(onMessage);
    lastChange = millis();  // Record the time of the initial LED update. / 記錄第一次更新 LED 的時間。
    show(true);  // Begin with the ACT LED lit. / 啟動時先點亮 ACT LED。
}

void loop()  // Run repeatedly while the sketch is active. / 草稿執行期間重複呼叫。
{
    IPC.poll();  // Handle messages from other apps. / 處理其他 APP 送來的訊息。
    if (!running) return;
    const unsigned long now = millis();  // Read elapsed milliseconds without blocking XDOS. / 讀取經過的毫秒數，讓 XDOS 繼續執行。
    if (now - lastChange >= interval) {  // Toggle after 500 ms. Unsigned subtraction handles wraparound. / 每 500 毫秒切換，無號減法可處理計時器回繞。
        lastChange = now;  // Start the next half-second interval. / 開始下一個半秒計時。
        show(!lit);  // Toggle the physical LED and its on-screen label. / 切換實體 LED 並更新畫面文字。
    }
}

extern "C" void xdos_stop_blink()
{
    xdos_arduino_set_act_led(false);  // Turn the ACT LED off when the XAPP closes. / 關閉 XAPP 時熄滅 ACT LED。
    running = true;  // Next open starts blinking again. / 下次開啟重新開始閃爍。
    interval = 500;
}

extern "C" void xdos_sketch_stop() { xdos_stop_blink(); }  // Expose cleanup to the Arduino XAPP launcher. / 讓 Arduino XAPP 啟動器可呼叫清理函式。
