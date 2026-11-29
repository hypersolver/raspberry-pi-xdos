# Debug builds (XDOS_WLAN_VERBOSE=1): the per-duplicate BSS messages flood the UART and
# hide the network selection lines; print them only at MSG_EXCESSIVE.
import sys, re
p = sys.argv[1]
s = open(p).read()
n = 0
for key in ('has multiple entries in the scan results', 'Previous last_update', 'New last_update',
            'Ignore this BSS entry since the previous update'):
    i = s.find(key)
    if i < 0: sys.exit('bss.c: missing ' + key)
    j = s.rfind('MSG_DEBUG', 0, i)
    s = s[:j] + 'MSG_EXCESSIVE' + s[j + len('MSG_DEBUG'):]
    n += 1
open(p, 'w').write(s)
