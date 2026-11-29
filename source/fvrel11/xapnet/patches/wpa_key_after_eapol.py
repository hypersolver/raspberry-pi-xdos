# 0073 (Wi-Fi took ~100 s, or never, to get an IP at boot): the 4-way handshake's last frame
# (EAPOL 4/4) goes through Circle's network task queue (l2_packet -> SendRaw), but the pairwise
# key is installed at once with a firmware command. When the key went in first, 4/4 left
# encrypted, the AP dropped it and deauthenticated ~10 s later, again and again (seen as
# "Associated" every ~11.7 s with no data getting through). Wait 50 ms before "txkey" so the
# network task sends 4/4 first (Linux brcmfmac also waits for pending 802.1X frames).
# 金鑰比 EAPOL 4/4 先裝進晶片 → 4/4 被加密送出、AP 丟棄並斷線。裝 txkey 前先等 50 ms。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = '#include <wlan/bcm4343.h>\n'
if s.count(a) != 1:
    sys.exit("driver_circle.cpp: include not found")
s = s.replace(a, a + '#include <circle/sched/scheduler.h>\n')
b = '''	if (set_tx)
	{
		assert (key_idx == 0);
		Command = "txkey";'''
if s.count(b) != 1:
    sys.exit("driver_circle.cpp: txkey not found")
s = s.replace(b, b + '''
		CScheduler::Get ()->MsSleep (50);	// XDOS 0073: let EAPOL 4/4 leave unencrypted first''')
open(p, 'w', encoding='latin-1').write(s)
