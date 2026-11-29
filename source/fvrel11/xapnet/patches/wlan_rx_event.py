# 0138: Wi-Fi receive wakes the net task (no more yield spin on Wi-Fi).
# Since 0137 the WLAN reader really sleeps until the SDIO card interrupt.  Let it tell the
# net task when a frame is queued, like the wired LAN7800 path (xdos_lan_wait).
# Wi-Fi 收到封包時喚醒網路程序，網路程序不再空轉輪詢。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()

a = "#include <assert.h>\n"
if s.count(a) < 1:
    sys.exit("bcm4343.cpp: include not found")
s = s.replace(a, a + '\nextern "C" { void xdos_wlan_rx_notify (void); extern volatile unsigned xdos_wlan_rxq_n; extern volatile int xdos_wlan_present; }   // 0138\n', 1)

a = ("\tunsigned nLength = m_RxQueue.Dequeue (pBuffer);\n\tif (nLength == 0)\n\t{\n\t\treturn FALSE;\n\t}\n")
if s.count(a) != 1:
    sys.exit("bcm4343.cpp: ReceiveFrame not found")
s = s.replace(a, "\txdos_wlan_present = 1;\n" + a + "\tif (xdos_wlan_rxq_n != 0)\n\t{\n\t\txdos_wlan_rxq_n--;\n\t}\n")

a = "\ts_pThis->m_RxQueue.Enqueue (pBuffer, nLength);\n"
if s.count(a) != 1:
    sys.exit("bcm4343.cpp: FrameReceived not found")
s = s.replace(a, a + "\txdos_wlan_rxq_n++;\n\txdos_wlan_rx_notify ();\n")
open(p, 'w', encoding='latin-1').write(s)
print("wlan: rx wakes the net task (0138)")
