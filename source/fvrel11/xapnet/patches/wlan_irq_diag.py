# 0131 diagnosis: why the WLAN reader still runs ~17,000 times/s with interrupt wakeup.
# Counts: sdiocardintr() calls that found the card interrupt already set vs. that blocked,
# and intwait() rounds where Intpend was 0 but the SDIO core Intstatus was not.
# Wi-Fi 中斷診斷計數。
import sys
eth, emmc = sys.argv[1], sys.argv[2]
s = open(emmc, encoding='latin-1').read()
# 0137: replace sdiocardintr() with an instrumented version.  xdos_ci_mode (UART WLIRQ n):
#   0 = original Plan9 logic, 1 = Linux style (CARD_INT status enable only while waiting),
#   2 = original + 2 us settle after the W1C before re-reading.
import re
m = re.search(r"int\nsdiocardintr\(int wait\)\n\{.*?\n\treturn i;\n\}\n", s, re.S)
if not m:
    sys.exit("emmc.c: sdiocardintr not found")
s = s[:m.start()] + """unsigned xdos_ci_set, xdos_ci_block, xdos_ci_dat1low, xdos_ci_pre, xdos_ci_pre_dat1low, xdos_ci_calls;
extern volatile int xdos_ci_mode;

int
sdiocardintr(int wait)
{
	volatile u32int *r;
	int i;

	r = (u32int*)EMMCREGS;
	xdos_ci_calls++;
	if(r[Interrupt] & Cardintr){ xdos_ci_pre++; if(!(r[Status] & (1<<21))) xdos_ci_pre_dat1low++; }
	if(xdos_ci_mode == 1)
		WR(Irptmask, r[Irptmask] | Cardintr);
	WR(Interrupt, Cardintr);
	if(xdos_ci_mode == 2)
		microdelay(2);
	if(r[Interrupt] & Cardintr){ xdos_ci_set++; if(!(r[Status] & (1<<21))) xdos_ci_dat1low++; } else xdos_ci_block++;
	while(((i = r[Interrupt]) & Cardintr) == 0){
		if(!wait){
			if(xdos_ci_mode == 1)
				WR(Irptmask, r[Irptmask] & ~Cardintr);
			return 0;
		}
		WR(Irpten, r[Irpten] | Cardintr);
		sleep(&emmc.cardr, cardintready, 0);
	}
	if(xdos_ci_mode == 1)
		WR(Irptmask, r[Irptmask] & ~Cardintr);
	WR(Interrupt, Cardintr);
	return i;
}
""" + s[m.end():]
open(emmc, 'w', encoding='latin-1').write(s)
s = open(eth, encoding='latin-1').read()
a = "\t\txdos_wl_polls++;\n\t\tif(i == 0){"
if s.count(a) != 1:
    sys.exit("ether4330.c: polls counter not found (wlan_stats.py first)")
s = s.replace(a, "\t\txdos_wl_polls++;\n\t\tif(i == 0 && cfgreadl(Fn1, ctlr->sdregs + Intstatus) != 0) xdos_wl_spur_st++;\n\t\tif(i == 0){")
s = s.replace("unsigned xdos_wl_rx, xdos_wl_tx,", "unsigned xdos_wl_spur_st;\nunsigned xdos_wl_rx, xdos_wl_tx,", 1)
open(eth, 'w', encoding='latin-1').write(s)
print("wlan: irq diagnosis counters")
