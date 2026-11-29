# 0073 Wi-Fi speed study: counters in the WLAN driver, printed by the kernel as a [WLAN]
# line next to [NET] every 5 s. rx/tx packets, time in intwait (waiting for the card
# interrupt), SDIO data transfers and their time. / Wi-Fi 驅動計數器（找傳輸慢的原因）。
import sys
eth, emmc = sys.argv[1], sys.argv[2]
s = open(eth, encoding='latin-1').read()
def rep(a, b):
    global s
    if s.count(a) != 1:
        sys.exit("ether4330.c: not found: " + repr(a[:60]))
    s = s.replace(a, b)
rep('static void\nintwait(Ctlr *ctlr, int wait)\n{\n\tulong ints, mbox;\n\tint i;\n',
    'extern unsigned xdos_clock_us(void);\n'
    'unsigned xdos_wl_rx, xdos_wl_tx, xdos_wl_waits, xdos_wl_wait_us, xdos_wl_polls;\n\n'
    'static void\nintwait(Ctlr *ctlr, int wait)\n{\n\tulong ints, mbox;\n\tint i;\n'
    '\tunsigned xt0 = xdos_clock_us();\n\txdos_wl_waits++;\n')
rep('\t\tif(ints & FrameInt)\n\t\t\tbreak;\n\t}\n\tpoperror();\n}',
    '\t\tif(ints & FrameInt)\n\t\t\tbreak;\n\t}\n\tpoperror();\n\txdos_wl_wait_us += xdos_clock_us() - xt0;\n}')
rep('\t\ti = sdiord(Fn0, Intpend);\n\t\tif(i == 0){',
    '\t\ti = sdiord(Fn0, Intpend);\n\t\txdos_wl_polls++;\n\t\tif(i == 0){')
rep('\tqunlock(&ctl->pktlock);\n\treturn b;\n}', '\tqunlock(&ctl->pktlock);\n\tif(b) xdos_wl_rx++;\n\treturn b;\n}')
rep('\t\tpacketrw(1, b->rp, len);\n\t\tctl->txseq++;', '\t\tpacketrw(1, b->rp, len);\n\t\txdos_wl_tx++;\n\t\tctl->txseq++;')
# why TX does not go out: window closed / flow-controlled / tx lock busy; last seq and window
rep('\tctl = edev->ctlr;\n\tif(!canqlock(&ctl->tlock))\n\t\treturn;',
    '\tctl = edev->ctlr;\n\txdos_wl_txcalls++;\n\tif(!canqlock(&ctl->tlock)){\n\t\txdos_wl_txbusy++;\n\t\treturn;\n\t}')
rep('\t\tif(ctl->txseq == ctl->txwindow){\n\t\t\t//print("f");',
    '\t\txdos_wl_seq = ctl->txseq;\n\t\txdos_wl_win = ctl->txwindow;\n\t\txdos_wl_fc = ctl->fcmask;\n\t\tif(ctl->txseq == ctl->txwindow){\n\t\t\txdos_wl_txwin++;\n\t\t\t//print("f");')
rep('\t\tif(ctl->fcmask & 1<<2){\n\t\t\t//print("x");',
    '\t\tif(ctl->fcmask & 1<<2){\n\t\t\txdos_wl_txfc++;\n\t\t\t//print("x");')
rep('unsigned xdos_wl_rx, xdos_wl_tx,', 'unsigned xdos_wl_txcalls, xdos_wl_txbusy, xdos_wl_txwin, xdos_wl_txfc, xdos_wl_seq, xdos_wl_win, xdos_wl_fc;\nunsigned xdos_wl_rx, xdos_wl_tx,')
open(eth, 'w', encoding='latin-1').write(s)
s = open(emmc, encoding='latin-1').read()
a = 'static void\nemmcio(int write, uchar *buf, int len)\n{'
if s.count(a) != 1: sys.exit("emmc.c: emmcio not found")
s = s.replace(a, 'extern unsigned xdos_clock_us(void);\nunsigned xdos_sd_io, xdos_sd_io_us;\n\n' + a + '\n\tunsigned xt0 = xdos_clock_us();')
b = '\tif(i)\n\t\tWR(Interrupt, i);\n\tpoperror();\n\tokay(0);\n}'
if s.count(b) != 1: sys.exit("emmc.c: emmcio end not found")
s = s.replace(b, '\tif(i)\n\t\tWR(Interrupt, i);\n\tpoperror();\n\tokay(0);\n\txdos_sd_io++;\n\txdos_sd_io_us += xdos_clock_us() - xt0;\n}')
open(emmc, 'w', encoding='latin-1').write(s)
