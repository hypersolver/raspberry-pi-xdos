# 0074 (user "有線網路傳輸優化"): Circle's TCP receive window is 10 segments (14.6 KB); the
# sender waits for an ACK every 14.6 KB, and with the net task running every few ms that
# held downloads to ~510 KiB/s. Use 40 segments (58.4 KB, below the 64 KB limit without the
# window-scale option). XDOS_TCP_WINDOW_SEGMENTS overrides it.
# TCP 接收視窗 10 段 → 40 段（58.4 KB），減少等待 ACK。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = '#define TCP_CONFIG_WINDOW\t\t(TCP_CONFIG_MSS * 10)'
if s.count(a) != 1:
    sys.exit("tcpconnection.cpp: TCP_CONFIG_WINDOW not found")
s = s.replace(a, '#ifndef XDOS_TCP_WINDOW_SEGMENTS\n#define XDOS_TCP_WINDOW_SEGMENTS 40\n#endif\n'
                 '#define TCP_CONFIG_WINDOW\t\t(TCP_CONFIG_MSS * XDOS_TCP_WINDOW_SEGMENTS)\t// XDOS 0074 (was 10)')
open(p, 'w', encoding='latin-1').write(s)

# 0128: count data segments that arrive ahead of RCV.NXT (a gap = lost frame) or behind it
# (a resend) for the [LAN] report. 統計亂序（掉包）與重送的資料段。
s = open(p, encoding='latin-1').read()
a = '\t\t// step 1 ( check sequence number)\n'
if s.count(a) != 1:
    sys.exit("tcpconnection.cpp: step 1 not found")
s = s.replace(a, '\t\tif (nSEG_LEN > 0 && nSEG_SEQ != m_nRCV_NXT)\t// XDOS 0128\n'
                 '\t\t{\n\t\t\tif ((int) (nSEG_SEQ - m_nRCV_NXT) > 0) xdos_tcp_gap++;\n\t\t\telse { xdos_tcp_dup++; if (m_nRCV_NXT - nSEG_SEQ <= nSEG_LEN) xdos_tcp_dup_near++; }\n\t\t}\n' + a)
s = 'extern "C" { extern volatile unsigned xdos_tcp_gap, xdos_tcp_dup, xdos_tcp_dup_near; }\t// XDOS 0128, kernel.cpp\n' + s
open(p, 'w', encoding='latin-1').write(s)
