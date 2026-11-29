# 0072 (user 2026-11-24 "重設WIFI save reconnect 不應該重開機 應該重連WIFI就好"):
# xdos_wpa_reload() re-reads SD:/wpa_supplicant.conf and reconnects, like SIGHUP does for
# wpa_supplicant on Linux. It runs inside wpa_supplicant's own event loop (a 0 s timeout),
# so the caller's task never touches its state directly (Circle tasks are cooperative).
# 不重開機重連 Wi-Fi：排一個 0 秒 timeout，在 wpa_supplicant 自己的事件迴圈裡重讀設定並重連。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = '#include "wpa_supplicant_i.h"\n'
if s.count(a) != 1:
    sys.exit("main_circle.cpp: include not found")
s = s.replace(a, a + '#include "eloop.h"\n')
b = 'int wpa_supplicant_main (const char *confname)'
if s.count(b) != 1:
    sys.exit("main_circle.cpp: main not found")
s = s.replace(b, '''static void xdos_reload_timeout (void *eloop_ctx, void *timeout_ctx)
{
	if (global != NULL && global->ifaces != NULL)
		wpa_supplicant_reload_configuration (global->ifaces);
}

extern "C" int xdos_wpa_reload (void)
{
	if (   global == NULL
	    || global->ifaces == NULL)
		return -1;

	eloop_cancel_timeout (xdos_reload_timeout, NULL, NULL);
	return eloop_register_timeout (0, 0, xdos_reload_timeout, NULL, NULL) == 0 ? 0 : -1;
}

''' + b)
open(p, 'w', encoding='latin-1').write(s)
