/* XDOS Wi-Fi scan API (0041, user 2026-11-24 "依照接收平均強度列出SSID列表").  Plain C.
 *
 * Callable from any core: the calls only touch shared state; the scan itself runs in a
 * Circle task on core 0. The onboard WLAN chip is brought up on the first scan when
 * XDOS runs on Ethernet (SD:/firmware/brcmfmac43455-sdio.* must exist).
 * A scan takes about 10 s: three rounds; each network's RSSI is averaged over the
 * rounds it was seen in (strongest BSS of that SSID per round).
 */
#ifndef XDOS_WIFI_API_H
#define XDOS_WIFI_API_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define XDOS_WIFI_ENOTSUP  -1   /* kernel built without Wi-Fi */
#define XDOS_WIFI_ENOFW    -2   /* firmware missing / WLAN chip did not start */
#define XDOS_WIFI_EBUSY    -3   /* a scan is already running */

#define XDOS_WIFI_STARTING  3   /* xdos_wifi_scan_state: WLAN chip starting (first scan, ~30 s) */

#define XDOS_WIFI_MAX_NETS 24

/* XdosWifiNet.secure (0077). Older apps test it as true/false: any nonzero = password. */
#define XDOS_WIFI_SEC_OPEN 0
#define XDOS_WIFI_SEC_PSK  1   /* WPA/WPA2-PSK: XDOS can join */
#define XDOS_WIFI_SEC_WPA3 2   /* WPA3 (SAE) only: this chip cannot join */
#define XDOS_WIFI_SEC_EAP  3   /* WPA2/WPA3-Enterprise (802.1X): not supported */
#define XDOS_WIFI_SEC_OTHER 4  /* 0086: unknown AKM or unreadable IEs: not supported.
                                  Older XAPPs treat any nonzero value as "password" (lock icon). */
#define XDOS_WIFI_SEC_WEP  5   /* 0087: WEP (privacy bit, no RSN/WPA IE): insecure, never supported
                                  (wpa_supplicant is built without CONFIG_WEP). */

typedef struct {
    char ssid[33];         /* 0-terminated; hidden networks are skipped */
    int8_t rssi;           /* average dBm (e.g. -45 strong, -85 weak) */
    uint8_t channel;
    uint8_t secure;        /* 0 open; nonzero = password: XDOS_WIFI_SEC_PSK / _WPA3 / _EAP */
    uint8_t seen;          /* rounds seen (1..3) */
} XdosWifiNet;

int xdos_wifi_scan_start(void);                    /* 0 started, <0 error */
/* 0 idle (no results yet), 1 scanning, 2 done, 3 chip starting, <0 last error */
int xdos_wifi_scan_state(void);
/* Copies the results sorted by average RSSI (strongest first); returns the count.
   During a scan the table fills in as networks are found (running averages). */
int xdos_wifi_scan_results(XdosWifiNet *out, int max);
/* Changes whenever the table changes: poll it and redraw / re-sort when it does. */
unsigned xdos_wifi_scan_revision(void);

#ifdef __cplusplus
}
#endif
#endif
