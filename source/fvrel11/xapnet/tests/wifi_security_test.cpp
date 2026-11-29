// 0086 host test for Security() in kernel/xdos_wifi.cpp (code copied in by the generator,
// keep in sync). Build: g++ -std=c++17 wifi_security_test.cpp && ./a.out
#include <cstdio>
#include <cstring>
#include <vector>
#define XDOS_WIFI_SEC_OPEN 0
#define XDOS_WIFI_SEC_PSK 1
#define XDOS_WIFI_SEC_WPA3 2
#define XDOS_WIFI_SEC_EAP 3
#define XDOS_WIFI_SEC_OTHER 4
#define XDOS_WIFI_SEC_WEP 5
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

std::vector<unsigned char> rec(std::vector<unsigned char> ies, bool badOff=false){
  std::vector<unsigned char> r(128,0); r.insert(r.end(),ies.begin(),ies.end());
  unsigned off=badOff?20:128, len=ies.size(); r[116]=off&255; r[117]=off>>8; r[120]=len&255; r[121]=len>>8; return r;}
std::vector<unsigned char> rsn(std::vector<unsigned char> akm){ std::vector<unsigned char> d={1,0,0,0x0F,0xAC,4,1,0,0,0x0F,0xAC,4,(unsigned char)akm.size(),0};
  for(auto a:akm){d.push_back(0);d.push_back(0x0F);d.push_back(0xAC);d.push_back(a);} d.insert(d.begin(),(unsigned char)d.size()); d.insert(d.begin(),48); return d;}
std::vector<unsigned char> wpa1(int akm){ std::vector<unsigned char> d={0,0x50,0xF2,1,1,0,0,0x50,0xF2,2,1,0,0,0x50,0xF2,2,1,0,0,0x50,0xF2,(unsigned char)akm};
  d.insert(d.begin(),(unsigned char)d.size()); d.insert(d.begin(),221); return d;}
int fails=0; void t(const char*n,std::vector<unsigned char> r,unsigned want){unsigned g=Security(r.data(),r.size()); printf("%-28s %u %s\n",n,g,g==want?"OK":"FAIL"); if(g!=want)fails++;}
int main(){
 t("WPA2-PSK",rec(rsn({2})),1); t("PSK+SAE transition",rec(rsn({2,8})),1); t("SAE only",rec(rsn({8})),2);
 t("802.1X only",rec(rsn({1})),3); t("WEP (no RSN/WPA)",rec({0,3,'a','b','c'}),5); t("WEP, no IEs at all",rec({}),5); t("RSN too short",rec({48,2,1,0}),4); t("unknown AKM 99",rec(rsn({99})),4);
 t("bad ie offset",rec(rsn({2}),true),4); t("WPA1 PSK",rec(wpa1(2)),1); t("WPA1 802.1X",rec(wpa1(1)),3);
 auto tr=rec(rsn({2})); tr[121]=0; tr[120]=200; t("ie length past record",tr,4);
 return fails;}
