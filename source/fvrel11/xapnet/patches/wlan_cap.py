# 0061 (WPA3 study): keep the firmware version and capability list ("cap" iovar) where XDOS
# can log them, to see whether this BCM43455 firmware does SAE (WPA3) itself.
import sys
p = sys.argv[1]
s = open(p).read()
a = '\tif(0) print("ether4330: %s\\n", version);\n'
if s.count(a) != 1:
    sys.exit("ether4330.c: version print not found")
s = s.replace(a, a +
    '\tstrncpy(xdos_wlan_ver, version, sizeof xdos_wlan_ver - 1);\n'
    '\tif(!waserror()){\n'
    '\t\tmemset(xdos_wlan_cap, 0, sizeof xdos_wlan_cap);\n'
    '\t\twlgetvar(ctlr, "cap", xdos_wlan_cap, sizeof xdos_wlan_cap - 1);\n'
    '\t\tpoperror();\n'
    '\t}\n')
b = 'static void\nwlinit(Ether *edev, Ctlr *ctlr)'
if s.count(b) != 1:
    sys.exit("ether4330.c: wlinit not found")
s = s.replace(b, 'char xdos_wlan_ver[128];\nchar xdos_wlan_cap[512];\n\n' + b)
open(p, 'w').write(s)
