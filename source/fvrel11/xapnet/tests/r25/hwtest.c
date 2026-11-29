/* R25 combined hardware test (Serial, PWM + GPIO interrupt, I2C scan, SPI loopback)
 * from a borrowed core.  Optional wiring for full coverage:
 *   GPIO18 (PWM ch1) -> GPIO17 (interrupt input)   [pin 12 -> pin 11]
 *   GPIO10 (MOSI)    -> GPIO9  (MISO)              [pin 19 -> pin 21]
 * Without the jumpers those parts report INFO instead of FAIL.
 * Output: "[HWTEST] ..." lines on the UART.  Close: "@XDOS XAPP2-CLOSE <slot>". */
#include <stdint.h>
#include <string.h>
#include "lvgl.h"
#include "xdos_sdk_v1.h"
#include "xdos_corejobs.h"
#include "xdos_serial_api.h"
#include "xdos_gpio_api.h"
#include "xdos_pwm_api.h"
#include "xdos_bus_api.h"

#define QLINES 16
typedef struct {
    const XdosHostApiV1 *api;
    int slot;
    volatile int core;
    int closing;
    lv_timer_t *timer;
    char lines[QLINES][120];
    volatile unsigned qhead, qtail;
} State;
static State st;

static void say(State *s, const char *text)
{
    if (s->qhead - s->qtail >= QLINES) return;
    lv_snprintf(s->lines[s->qhead % QLINES], 120, "[HWTEST] %s\r\n", text);
    __sync_synchronize();
    ++s->qhead;
}

static int32_t job(void *arg)
{
    State *s = (State *)arg;
    char text[120];
    int fails = 0;

    /* (a) Serial: write a prompt, wait up to 10 s for one console line, echo it. */
    const char *prompt = "HWTEST-SERIAL: type a line\r\n";
    xdos_serial_write(prompt, strlen(prompt));
    char in[64];
    unsigned got = 0;
    const uint32_t t0 = xdos_core_time_us();
    while ((xdos_core_time_us() - t0) < 10000000u) {
        int c = xdos_serial_read();
        if (c < 0) { if (xdos_core_sleep_us(1000)) return -1; continue; }
        if (c == '\n') break;
        if (got < sizeof in - 1) in[got++] = (char)c;
    }
    in[got] = 0;
    lv_snprintf(text, sizeof text, "%s serial read \"%s\"", got ? "PASS" : "FAIL", in);
    say(s, text);
    fails += !got;
    lv_snprintf(text, sizeof text, "HWTEST-ECHO: %s\r\n", in);
    xdos_serial_write(text, strlen(text));

    /* (b) PWM GPIO18 1 kHz 50 %, count rising edges on GPIO17 for 1 s. */
    int r = xdos_pwm_config(1000, 100);
    int a = xdos_pwm_attach(18);
    int w = xdos_pwm_write(18, 50);
    int g = xdos_gpio_attach(17, XDOS_GPIO_RISING | XDOS_GPIO_PULLDOWN);
    lv_snprintf(text, sizeof text, "%s pwm config/attach/write %d/%d/%d, gpio attach %d",
                (r | a | w | g) ? "FAIL" : "PASS", r, a, w, g);
    say(s, text);
    fails += (r | a | w | g) != 0;
    const uint32_t e0 = xdos_gpio_events(17);
    const uint32_t t1 = xdos_core_time_us();
    unsigned wakes = 0;
    while ((xdos_core_time_us() - t1) < 1000000u) {
        const int64_t m = xdos_gpio_wait_event(20000);
        if (m < 0) return -1;
        if (m & (1u << 17)) ++wakes;
    }
    const uint32_t edges = xdos_gpio_events(17) - e0;
    const int in_range = edges >= 900 && edges <= 1100;
    lv_snprintf(text, sizeof text, "%s gpio17 edges in 1 s = %u (expect ~1000 with GPIO18->GPIO17 jumper), wakes %u",
                in_range ? "PASS" : edges == 0 ? "INFO" : "FAIL", (unsigned)edges, wakes);
    say(s, text);
    fails += !in_range && edges != 0;
    xdos_gpio_detach(17);
    xdos_pwm_detach(18);

    /* (c) I2C scan. */
    r = xdos_i2c_begin(100000);
    char found[96] = "";
    unsigned n = 0;
    if (!r) {
        for (unsigned addr = 0x08; addr <= 0x77; ++addr) {
            uint8_t b;
            if (xdos_i2c_read(addr, &b, 1) == 1) {
                char one[8];
                lv_snprintf(one, sizeof one, " %02X", addr);
                if (strlen(found) + 4 < sizeof found) strcat(found, one);
                ++n;
            }
        }
    }
    lv_snprintf(text, sizeof text, "%s i2c begin %d, %u device(s):%s", r ? "FAIL" : n ? "PASS" : "INFO", r, n, found);
    say(s, text);
    fails += r != 0;

    /* (d) SPI loopback. */
    r = xdos_spi_begin(1000000, 0);
    uint8_t tx[16], rx[16];
    for (unsigned i = 0; i < sizeof tx; ++i) tx[i] = (uint8_t)(0xA5 ^ (i * 17));
    memset(rx, 0, sizeof rx);
    const int t = r ? -1 : xdos_spi_transfer(0, tx, rx, sizeof tx);
    const int same = t == (int)sizeof tx && !memcmp(tx, rx, sizeof tx);
    lv_snprintf(text, sizeof text, "%s spi begin %d transfer %d loopback %s", r || t != (int)sizeof tx ? "FAIL" : same ? "PASS" : "INFO",
                r, t, same ? "match (GPIO10->GPIO9 jumper)" : "no match (no jumper?)");
    say(s, text);
    fails += r || t != (int)sizeof tx;

    lv_snprintf(text, sizeof text, "DONE fails=%d", fails);
    say(s, text);
    return fails;
}

static void tick(lv_timer_t *timer)
{
    State *s = (State *)lv_timer_get_user_data(timer);
    while (s->qtail != s->qhead) {
        __sync_synchronize();
        if (s->api && s->api->log) s->api->log(s->api->context, s->lines[s->qtail % QLINES]);
        ++s->qtail;
    }
    int32_t r = 0;
    const int state = s->core >= 0 ? xdos_core_job_state((unsigned)s->core, &r) : -2;
    if (s->closing && (state == 0 || state == -2)) {
        if (s->core >= 0) xdos_core_reclaim((unsigned)s->core);
        lv_timer_delete(s->timer);
        s->timer = 0;
        xdos_v2_exit(s->slot);
    }
}

static void on_close(void *ctx)
{
    State *s = (State *)ctx;
    s->closing = 1;
    if (s->core >= 0) xdos_core_request_stop((unsigned)s->core);
}

int32_t xapp_entry(const XdosHostApiV1 *api)
{
    State *s = &st;
    memset(s, 0, sizeof *s);
    s->api = api;
    s->core = -1;
    s->slot = xdos_v2_slot_of((const void *)xapp_entry);
    if (s->slot < 0) return -1;
    xdos_v2_register_close(s->slot, on_close, s);
    s->timer = lv_timer_create(tick, 50, s);
    s->core = xdos_core_lend_any(job, s);
    if (s->core < 0) { say(s, "FAIL no core may be lent"); s->closing = 1; }
    else say(s, "job started on a borrowed core");
    return 0;
}
