// XDOS Wi-Fi scan service (0041, see xdos_wifi_api.h). Core 0 task; callers any core.
extern "C" void xdos_mark_clean_shutdown();   // 0081 (kernel.cpp)
#include "xdos_wifi_api.h"
#include <circle/sched/task.h>
#include <circle/sched/scheduler.h>
#include <circle/synchronize.h>
#include <circle/netdevice.h>
#include <circle/logger.h>
#include <circle/timer.h>
#include <circle/startup.h>
#include <string.h>
#ifndef XDOS_HAS_WIFI
#define XDOS_HAS_WIFI 0
#endif
#if XDOS_HAS_WIFI
#include <wlan/bcm4343.h>
#endif

extern "C" volatile int xdos_background_busy;
volatile int xdos_background_busy;   // > 0: kernel loop yields instead of WFE (0051)

extern "C" char xdos_wlan_ver[128], xdos_wlan_cap[512];   // ether4330.c (0061)
extern "C" unsigned xdos_wlan_sdio_hz __attribute__((weak));  // emmc.c (0071, XDOS_WLAN_HS=1)
extern "C" unsigned xdos_clock_us(void) { return CTimer::GetClockTicks(); }   // 0073 driver counters
// Firmware version and capability list, e.g. "... sae ..." = SAE (WPA3) in firmware.
void xdos_wifi_log_firmware()
{
    CLogger::Get()->Write("WIFI", LogWarning, "firmware: %s", xdos_wlan_ver);
    CLogger::Get()->Write("WIFI", LogWarning, "cap: %s", xdos_wlan_cap);
    if (&xdos_wlan_sdio_hz && xdos_wlan_sdio_hz)
        CLogger::Get()->Write("WIFI", LogWarning, "SDIO high speed: %u kHz, 4-bit, DMA", xdos_wlan_sdio_hz / 1000);
    else
        CLogger::Get()->Write("WIFI", LogWarning, "SDIO: 25 MHz, 4-bit, DMA");
}

namespace {
volatile int state;          // 0 idle, 1 scanning, 2 done, <0 error
volatile int requested;
volatile unsigned count;
volatile unsigned revision;      // bumped on every published update (0057)
XdosWifiNet nets[XDOS_WIFI_MAX_NETS];

#if XDOS_HAS_WIFI
CBcm4343Device *device;
volatile bool deviceReady;
bool wifiMode;                       // XDOS runs its network on Wi-Fi
bool watchEthernet = true;           // switch to the cable when it is plugged in
void (*statusText)(const char *);    // desktop network status line

struct Acc { char ssid[33]; int sum; int roundBest; unsigned char seen, channel, secure; bool inRound; };
Acc acc[XDOS_WIFI_MAX_NETS * 2];
unsigned accCount;

unsigned Le16(const unsigned char *p) { return p[0] | p[1] << 8; }
unsigned Le32(const unsigned char *p) { return Le16(p) | Le16(p + 2) << 16; }

// 0086: WPA1 vendor IE (00-50-F2 type 1): version 2 B, group 4 B, pairwise count + list,
// AKM count + list; 00-50-F2:2 = PSK, :1 = 802.1X. Old IEs without the AKM list are PSK.
void WpaVendorAkm(const unsigned char *d, unsigned len, bool &psk, bool &eap)
{
    unsigned o = 4 + 2 + 4;                                 // OUI+type, version, group
    if (o + 2 > len) { psk = true; return; }
    o += 2 + 4 * Le16(d + o);
    if (o + 2 > len) { psk = true; return; }
    const unsigned akms = Le16(d + o);
    o += 2;
    for (unsigned k = 0; k < akms && o + 4 <= len; ++k, o += 4) {
        if (d[o] != 0x00 || d[o + 1] != 0x50 || d[o + 2] != 0xF2) continue;
        if (d[o + 3] == 2) psk = true;
        if (d[o + 3] == 1) eap = true;
    }
}

// 0077: security of one BSS record from its IEs (ie_offset u16 @116, ie_length u32 @120,
// offsets of brcmf_bss_info_le as in hostap driver_circle.cpp, checked with offsetof).
unsigned Security(const unsigned char *b, unsigned recLen)
{
    const unsigned ieOff = Le16(b + 116), ieLen = Le32(b + 120);
    // 0086 (Codex review of 0077): unreadable IEs, WEP and unknown AKMs are not reported as
    // PSK any more - XDOS (Circle wpa_supplicant) joins WPA/WPA2-PSK only.
    // 無法解析、WEP、未知 AKM 不再當成 PSK，標為不支援／未知。
    if (ieOff < 128 || ieOff > recLen || ieLen > recLen - ieOff) return XDOS_WIFI_SEC_OTHER;
    const unsigned char *ie = b + ieOff, *end = ie + ieLen;
    bool psk = false, sae = false, eap = false, wpa1 = false, rsnOrWpa = false;
    while (ie + 2 <= end && ie + 2 + ie[1] <= end) {
        const unsigned id = ie[0], len = ie[1];
        const unsigned char *d = ie + 2;
        if (id == 221 && len >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 1)
            { WpaVendorAkm(d, len, wpa1, eap); rsnOrWpa = true; }   // WPA (vendor IE)
        if (id == 48) rsnOrWpa = true;
        if (id == 48 && len >= 8) {                         // RSN
            unsigned o = 2 + 4;                             // version, group cipher
            const unsigned pairwise = o + 2 <= len ? Le16(d + o) : 0;
            o += 2 + 4 * pairwise;
            const unsigned akms = o + 2 <= len ? Le16(d + o) : 0;
            o += 2;
            for (unsigned k = 0; k < akms && o + 4 <= len; ++k, o += 4) {
                if (d[o] != 0x00 || d[o + 1] != 0x0F || d[o + 2] != 0xAC) continue;
                switch (d[o + 3]) {
                case 2: case 6: psk = true; break;
                case 8: case 24: sae = true; break;
                case 1: case 5: eap = true; break;
                }
            }
        }
        ie += 2 + len;
    }
    if (psk || wpa1) return XDOS_WIFI_SEC_PSK;
    if (sae) return XDOS_WIFI_SEC_WPA3;
    if (eap) return XDOS_WIFI_SEC_EAP;
    // 0087 (user 2026-11-25 「取消支援WEP」): privacy without any RSN/WPA IE is WEP -
    // insecure and never offered. / 只有 privacy、沒有 RSN/WPA IE＝WEP，不安全、不支援。
    if (!rsnOrWpa && ie == end) return XDOS_WIFI_SEC_WEP;
    return XDOS_WIFI_SEC_OTHER;                             // unknown AKM / bad IEs
}

// brcmf_escan_result_le: buflen[4] version[4] sync_id[2] bss_count[2], then
// brcmf_bss_info_le records: version[4] length[4] BSSID[6] beacon[2] capability[2]
// SSID_len[1] SSID[32] pad[1] rateset{count[4] rates[16]} pad[...] chanspec@72 ... RSSI@78 ...
// Returns false on the end-of-scan message (bss_count 0).
bool Parse(const unsigned char *buf, unsigned len)
{
    if (len < 12) return true;
    const unsigned bssCount = Le16(buf + 10);
    if (!bssCount) return false;
    unsigned off = 12;
    for (unsigned i = 0; i < bssCount && off + 80 <= len; ++i) {
        const unsigned char *b = buf + off;
        const unsigned recLen = Le32(b + 4);
        if (Le32(b) != 109 || recLen < 80 || off + recLen > len) break;
        const unsigned capability = Le16(b + 16);
        const unsigned ssidLen = b[18] > 32 ? 32 : b[18];
        // Offsets of brcmf_bss_info_le as the firmware lays it out (natural alignment, same
        // struct as hostap driver_circle.cpp): rateset.count at 52, chanspec 72, RSSI 78.
        // (0049 read 71/76: RSSI came out as garbage/0, so every AP showed no signal.)
        const unsigned chanspec = Le16(b + 72);
        const int rssi = short(Le16(b + 78));
        off += recLen;
        if (!ssidLen || !b[19]) continue;   // hidden network
        char ssid[33];
        memcpy(ssid, b + 19, ssidLen);
        ssid[ssidLen] = 0;
        unsigned k = 0;
        while (k < accCount && strcmp(acc[k].ssid, ssid)) ++k;
        if (k == accCount) {
            if (accCount == sizeof acc / sizeof *acc) continue;
            acc[k] = {};
            strcpy(acc[k].ssid, ssid);
            ++accCount;
        }
        Acc &a = acc[k];
        if (!a.inRound || rssi > a.roundBest) { a.roundBest = rssi; a.channel = chanspec & 0xFF; }
        a.inRound = true;
        if (capability & 0x10) {
            // 0077: what the network asks for, from its RSN IE (AKM suites 00-0F-AC:x).
            // PSK (2) / PSK-SHA256 (6) or a WPA1 IE: usable (WPA2-PSK). SAE (8) / SAE-EXT (24)
            // only: WPA3-only, this chip cannot join (minimal firmware, no SAE). 802.1X only:
            // enterprise. One usable BSS makes the SSID usable.
            // 依 RSN IE 判斷：有 PSK 可用；只有 SAE = 只支援 WPA3；只有 802.1X = 企業版。
            const unsigned kind = Security(b, recLen);
            // Merge per SSID: PSK wins, then WPA3 (2) < 802.1X (3) < other (4) < WEP (5).
            if (!a.secure || kind == XDOS_WIFI_SEC_PSK) a.secure = kind;
            else if (a.secure != XDOS_WIFI_SEC_PSK && kind < a.secure) a.secure = kind;
        }
    }
    return true;
}

void EndRound()
{
    for (unsigned k = 0; k < accCount; ++k)
        if (acc[k].inRound) { acc[k].sum += acc[k].roundBest; ++acc[k].seen; acc[k].inRound = false; }
}

void Publish()
{
    XdosWifiNet out[XDOS_WIFI_MAX_NETS];
    unsigned n = 0;
    for (unsigned k = 0; k < accCount; ++k) {
        // Rounds finished so far plus the running round (0057: results appear as they come).
        const int seen = acc[k].seen + (acc[k].inRound ? 1 : 0);
        if (!seen) continue;
        XdosWifiNet net{};
        strcpy(net.ssid, acc[k].ssid);
        net.rssi = (signed char)((acc[k].sum + (acc[k].inRound ? acc[k].roundBest : 0)) / seen);
        net.channel = acc[k].channel;
        net.secure = acc[k].secure;
        net.seen = (unsigned char)seen;
        unsigned pos = n < XDOS_WIFI_MAX_NETS ? n : XDOS_WIFI_MAX_NETS;
        while (pos > 0 && out[pos - 1].rssi < net.rssi) {   // insertion, strongest first
            if (pos < XDOS_WIFI_MAX_NETS) out[pos] = out[pos - 1];
            --pos;
        }
        if (pos < XDOS_WIFI_MAX_NETS) { out[pos] = net; if (n < XDOS_WIFI_MAX_NETS) ++n; }
    }
    count = 0;                      // readers skip while the table changes
    DataMemBarrier();
    memcpy(nets, out, n * sizeof *out);
    DataMemBarrier();
    count = n;
    ++revision;
}

void RunScan()
{
    if (!deviceReady) {
        CLogger::Get()->Write("WIFI", LogWarning, "Starting WLAN chip for scanning");
        state = XDOS_WIFI_STARTING;
        const unsigned t0 = CTimer::GetClockTicks();
        ++xdos_background_busy;                         // firmware upload: many short SDIO waits
        const bool started = device->Initialize();
        --xdos_background_busy;
        if (!started) {
            CLogger::Get()->Write("WIFI", LogWarning, "WLAN chip did not start (firmware in SD:/firmware/?)");
            state = XDOS_WIFI_ENOFW;
            return;
        }
        CLogger::Get()->Write("WIFI", LogWarning, "WLAN chip ready in %u ms", (CTimer::GetClockTicks() - t0) / 1000);
        xdos_wifi_log_firmware();
        deviceReady = true;
        state = 1;
    } else if (!wifiMode) {
        device->Control("up");                         // wake the radio from standby
        CScheduler::Get()->MsSleep(200);
    }
    static unsigned char buf[FRAME_BUFFER_SIZE];
    unsigned len;
    while (device->ReceiveScanResult(buf, &len)) {}   // drop stale results
    accCount = 0;
    device->Control("escan 3");                       // a new scan every 3 s
    unsigned rounds = 0;
    for (unsigned t = 0; t < 140 && rounds < 3; ++t) {   // at most 14 s
        CScheduler::Get()->MsSleep(100);
        bool changed = false;
        while (device->ReceiveScanResult(buf, &len)) {
            changed = true;
            if (!Parse(buf, len)) { EndRound(); ++rounds; }
        }
        if (changed) Publish();                  // show what has been found so far
    }
    device->Control("escan 0");
    // 0044 (user "有線網路連接的時候WIFI 自動斷線進待機模式"): on Ethernet the radio goes
    // back to standby after a scan. On Ethernet the chip is otherwise never started.
    if (!wifiMode) device->Control("down");
    EndRound();
    Publish();
    CLogger::Get()->Write("WIFI", LogWarning, "Scan: %u networks in %u rounds, strongest %d / %d / %d dBm (ch %u / %u / %u)",
                          (unsigned)count, rounds, count > 0 ? nets[0].rssi : 0, count > 1 ? nets[1].rssi : 0,
                          count > 2 ? nets[2].rssi : 0, count > 0 ? nets[0].channel : 0u,
                          count > 1 ? nets[1].channel : 0u, count > 2 ? nets[2].channel : 0u);
    state = 2;
}

// 0043 (user 2026-11-24 "先有線網路 再來WIFI, 有線網路連接的時候WIFI 自動斷線"):
// while XDOS runs on Wi-Fi, watch the onboard Ethernet; once its link has been up for
// ~4 s, leave the Wi-Fi network (disassoc + down) and restart, so the boot selection
// (Ethernet first) brings XDOS up on the cable. Circle's network stack is bound to one
// device for its lifetime, so the switch needs a restart.
void WatchEthernet()
{
    static unsigned ticks, upCount;
    if (!wifiMode || !watchEthernet || ++ticks % 20) return;   // every 2 s
    CNetDevice *wired = CNetDevice::GetNetDevice(NetDeviceTypeEthernet);
    if (!wired) return;
    wired->UpdatePHY();
    upCount = wired->IsLinkUp() ? upCount + 1 : 0;
    if (upCount < 2) return;
    CLogger::Get()->Write("WIFI", LogWarning, "Ethernet link up: Wi-Fi disconnected, restarting on Ethernet");
    if (statusText) statusText("ETH: CABLE IN, WIFI OFF, RESTART");
    device->Control("disassoc 3");                    // 3 = deauth: station leaving
    device->Control("down");
    CScheduler::Get()->MsSleep(2000);
    xdos_mark_clean_shutdown();   // 0081: orderly restart
    reboot();
}

// 0073: DHCP right after Wi-Fi associates. Circle's DHCP client sends its first request at
// start-up, before WPA2 finishes, then waits 60 s; now a new association restarts it at once
// (boot to IP went from ~70 s to a few seconds). / Wi-Fi 連上後立刻重做 DHCP，不用等 60 秒。
extern "C" volatile int xdos_dhcp_restart;   // circle-net/dhcpclient.cpp (0072)
void WatchLink()
{
    static bool wasUp;
    if (!wifiMode) { wasUp = false; return; }
    const bool up = device->IsLinkUp();
    if (up && !wasUp) {
        CLogger::Get()->Write("WIFI", LogWarning, "Associated; starting DHCP");
        xdos_dhcp_restart = 1;
    }
    wasUp = up;
}

class ScanTask : public CTask {
public:
    ScanTask() { SetName("wifiscan"); }
    void Run() override
    {
        for (;;) {
            CScheduler::Get()->MsSleep(100);
            WatchEthernet();
            WatchLink();
            if (!requested) continue;
            requested = 0;
            RunScan();
        }
    }
};
#endif
}

#if XDOS_HAS_WIFI
// Called once by the kernel's network task (core 0). ready: chip already initialized;
// onWifi: the network runs on Wi-Fi (then a cable switches it to Ethernet).
void xdos_wifi_attach(CBcm4343Device *dev, bool ready, bool onWifi, bool watchCable, void (*status)(const char *))
{
    device = dev;
    deviceReady = ready;
    wifiMode = onWifi && ready;
    watchEthernet = watchCable;   // false with ETHERNET=OFF (0069)
    statusText = status;
    new ScanTask;
}
#endif

#if XDOS_HAS_WIFI
// 0072: the kernel starts the network on Wi-Fi late (no restart), after the Settings app
// saved a network while XDOS had none. Waits for a running scan, starts the chip if the
// scanner has not, and from then on treats Wi-Fi as the network (no standby after scans).
// 0072：沒有網路時存了 Wi-Fi 設定，不重開機直接在 Wi-Fi 上啟動網路。
bool xdos_wifi_take_for_network()
{
    if (!device) return false;
    while (requested || state == 1 || state == XDOS_WIFI_STARTING) CScheduler::Get()->MsSleep(100);
    if (!deviceReady) {
        ++xdos_background_busy;
        const bool started = device->Initialize();
        --xdos_background_busy;
        if (!started) return false;
        xdos_wifi_log_firmware();
        deviceReady = true;
    } else {
        device->Control("up");
        CScheduler::Get()->MsSleep(200);
    }
    wifiMode = true;
    return true;
}
#endif

extern "C" int xdos_wifi_scan_start(void)
{
#if XDOS_HAS_WIFI
    if (!device) return XDOS_WIFI_ENOTSUP;
    if (state == 1 || state == XDOS_WIFI_STARTING) return XDOS_WIFI_EBUSY;
    state = 1;
    DataMemBarrier();
    requested = 1;
    return 0;
#else
    return XDOS_WIFI_ENOTSUP;
#endif
}

extern "C" int xdos_wifi_scan_state(void) { return state; }

extern "C" int xdos_wifi_scan_results(XdosWifiNet *out, int max)
{
    if (!out || max <= 0) return 0;
    int n = int(count);
    if (n > max) n = max;
    memcpy(out, nets, unsigned(n) * sizeof *out);
    return n;
}

extern "C" unsigned xdos_wifi_scan_revision(void) { return revision; }
