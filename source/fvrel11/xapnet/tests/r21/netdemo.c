/* R21 test: the network API (xdos_net_api.h) used from a borrowed core.
 * Reads "SD:/XDOS/INBOX/NETTEST.CFG" = "<host ip a.b.c.d> <base port>" on core 0, then the
 * job (on a borrowed core) runs:
 *   1. TCP client -> host:<base>     sends "R21-HELLO\n", expects a reply containing "R21-OK"
 *   2. UDP        -> host:<base+1>   sends "R21-UDP",     expects "R21-UDP-ECHO"
 *   3. TCP server on <base+2>        host connects, sends "PING", the app answers "PONG\n"
 *   4. DNS "localhost.invalid"       result only reported (no DNS server is required)
 * Progress lines "[NETDEMO] ..." go to the UART (printed by core 0 from a message queue).
 * Close: "@XDOS XAPP2-CLOSE <slot>". */
#include <stdint.h>
#include <string.h>
#include "lvgl.h"
#include "xdos_sdk_v1.h"
#include "xdos_corejobs.h"
#include "xdos_net_api.h"
#include "fatfs/ff.h"

#define QLINES 16
typedef struct {
    const XdosHostApiV1 *api;
    int slot;
    volatile int core;
    uint8_t host[4];
    uint16_t port;
    int closing;
    lv_timer_t *timer;
    char lines[QLINES][96];
    volatile unsigned qhead, qtail;
} State;

static State st;

static void say(State *s, const char *text)
{
    if (s->qhead - s->qtail >= QLINES) return;
    char *line = s->lines[s->qhead % QLINES];
    lv_snprintf(line, 96, "[NETDEMO] %s\r\n", text);
    __sync_synchronize();
    ++s->qhead;
}

static int wait_until(int (*ready)(int), int h, uint32_t ms)
{
    const uint32_t t0 = xdos_core_time_us();
    while ((xdos_core_time_us() - t0) / 1000u < ms) {
        const int r = ready(h);
        if (r != 0) return r;
        if (xdos_core_sleep_us(2000)) return -100;
    }
    return 0;
}

static int contains(const char *hay, unsigned n, const char *needle)
{
    const unsigned k = strlen(needle);
    for (unsigned i = 0; i + k <= n; ++i) if (!memcmp(hay + i, needle, k)) return 1;
    return 0;
}

static int32_t job(void *arg)
{
    State *s = (State *)arg;
    char text[96], buf[256];
    int passed = 0;
    const uint32_t t0 = xdos_core_time_us();
    while (!xdos_net_ready()) {
        if ((xdos_core_time_us() - t0) > 30000000u) { say(s, "FAIL network not ready"); return -1; }
        if (xdos_core_sleep_us(100000)) return -1;
    }
    uint8_t me[4];
    xdos_net_local_ip(me);
    lv_snprintf(text, sizeof text, "net ready %d.%d.%d.%d on core %d", me[0], me[1], me[2], me[3], xdos_this_core());
    say(s, text);

    /* 1. TCP client */
    int h = xdos_tcp_open(s->host, s->port);
    int st1 = h >= 0 ? wait_until(xdos_tcp_state, h, 5000) : h;
    if (st1 == 1) {
        xdos_tcp_send(h, "R21-HELLO\n", 10);
        unsigned got = 0;
        const uint32_t t1 = xdos_core_time_us();
        while (got < sizeof buf - 1 && (xdos_core_time_us() - t1) < 5000000u) {
            const int n = xdos_tcp_recv(h, buf + got, sizeof buf - 1 - got);
            if (n < 0) break;
            got += (unsigned)n;
            if (contains(buf, got, "R21-OK")) break;
            if (xdos_core_sleep_us(2000)) break;
        }
        const int ok = contains(buf, got, "R21-OK");
        lv_snprintf(text, sizeof text, "%s tcp client %u bytes", ok ? "PASS" : "FAIL", got);
        say(s, text);
        passed += ok;
    } else {
        lv_snprintf(text, sizeof text, "FAIL tcp client connect %d", st1);
        say(s, text);
    }
    if (h >= 0) xdos_tcp_close(h);

    /* 2. UDP echo */
    int u = xdos_udp_open(0);
    int ok = 0;
    if (u >= 0) {
        xdos_core_sleep_us(50000);              /* let the socket bind */
        for (int tries = 0; tries < 3 && !ok; ++tries) {
            xdos_udp_sendto(u, s->host, (uint16_t)(s->port + 1), "R21-UDP", 7);
            const uint32_t t1 = xdos_core_time_us();
            while (!ok && (xdos_core_time_us() - t1) < 1000000u) {
                uint8_t ip[4]; uint16_t port;
                const int n = xdos_udp_recvfrom(u, buf, sizeof buf - 1, ip, &port);
                if (n > 0) ok = contains(buf, (unsigned)n, "R21-UDP-ECHO");
                else if (xdos_core_sleep_us(2000)) break;
            }
        }
        xdos_udp_close(u);
    }
    say(s, ok ? "PASS udp echo" : "FAIL udp echo");
    passed += ok;

    /* 3. TCP server */
    int l = xdos_tcp_listen((uint16_t)(s->port + 2));
    ok = 0;
    if (l >= 0) {
        lv_snprintf(text, sizeof text, "listening on %u", (unsigned)(s->port + 2));
        say(s, text);
        const uint32_t t1 = xdos_core_time_us();
        int c = -1;
        while (c < 0 && (xdos_core_time_us() - t1) < 20000000u) {
            c = xdos_tcp_accept(l);
            if (c < 0 && xdos_core_sleep_us(5000)) break;
        }
        if (c >= 0) {
            unsigned got = 0;
            const uint32_t t2 = xdos_core_time_us();
            while (!contains(buf, got, "PING") && (xdos_core_time_us() - t2) < 5000000u) {
                const int n = xdos_tcp_recv(c, buf + got, sizeof buf - 1 - got);
                if (n < 0) break;
                got += (unsigned)n;
                if (!n && xdos_core_sleep_us(2000)) break;
            }
            if (contains(buf, got, "PING")) { xdos_tcp_send(c, "PONG\n", 5); ok = 1; xdos_core_sleep_us(200000); }
            xdos_tcp_close(c);
        }
        xdos_tcp_close(l);
    }
    say(s, ok ? "PASS tcp server" : "FAIL tcp server");
    passed += ok;

    /* 4. DNS (reported only) */
    const int q = xdos_dns_start("localhost.invalid");
    uint8_t ip[4] = {0};
    int r = 0;
    const uint32_t t3 = xdos_core_time_us();
    while (q >= 0 && (r = xdos_dns_poll(q, ip)) == 0 && (xdos_core_time_us() - t3) < 8000000u)
        if (xdos_core_sleep_us(10000)) break;
    lv_snprintf(text, sizeof text, "INFO dns query handle %d result %d", q, r);
    say(s, text);

    lv_snprintf(text, sizeof text, "DONE %d/3 passed", passed);
    say(s, text);
    return passed;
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

static int parse_cfg(State *s)
{
    FIL f;
    char text[48] = {0};
    UINT got = 0;
    if (f_open(&f, "SD:/XDOS/INBOX/NETTEST.CFG", FA_READ) != FR_OK) return 0;
    f_read(&f, text, sizeof text - 1, &got);
    f_close(&f);
    unsigned v[5] = {0}, i = 0;
    for (const char *p = text; *p && i < 5; ++p) {
        if (*p >= '0' && *p <= '9') { v[i] = v[i] * 10 + (unsigned)(*p - '0'); continue; }
        if (p > text && p[-1] >= '0' && p[-1] <= '9') ++i;
    }
    if (i < 4) return 0;
    for (int k = 0; k < 4; ++k) s->host[k] = (uint8_t)v[k];
    s->port = (uint16_t)(v[4] ? v[4] : 8765);
    return 1;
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
    if (!parse_cfg(s)) { say(s, "FAIL SD:/XDOS/INBOX/NETTEST.CFG missing or bad"); s->closing = 1; return 0; }
    s->core = xdos_core_lend_any(job, s);
    if (s->core < 0) { say(s, "FAIL no core may be lent"); s->closing = 1; }
    else say(s, "job started on a borrowed core");
    return 0;
}
