# 0071 (user 2026-11-24 "優化WIFI 傳輸 與 DMA"): run the Wi-Fi SDIO bus in high-speed mode.
# ether4330.c already sets EHS in the BCM43455's CCCR (Fn0 register 0x13), but the Arasan host
# stayed at 25 MHz. When that CCCR write is seen, switch the host to 50 MHz. The
# BCM2835 Arasan has no usable HISPD bit (Linux: SDHCI_QUIRK_NO_HISPD_BIT), so only the clock
# changes (the divider gives the nearest rate not above it). Data already moves by DMA.
# Wi-Fi SDIO 改用高速模式：卡片已設 EHS，主機端一併切 Hispeed 與 50 MHz（DMA 原本就有）。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = '\t}else if(cmd == IORWdirect && (arg & ~0xFF) == (1<<31|0<<28|7<<9)){'
if s.count(a) != 1:
    sys.exit("emmc.c: bus width hook not found")
s = s.replace(a,
    '\t}else if(cmd == IORWdirect && (arg & ~0xFF) == (1<<31|0<<28|0x13<<9) && (arg & 2)){\n'
    '\t\t/* XDOS 0071: CCCR EHS set -> host clock 50 MHz (no HISPD on BCM2835) */\n'
    '\t\tdelay(1);\n'
    '\t\temmcclk(SDfreqhs);\n'
    '\t\tdelay(1);\n'
    '\t\txdos_wlan_sdio_hz = emmc.extclk / (2 * ((emmc.extclk + 2*SDfreqhs - 1) / (2*SDfreqhs)));\n'
    + a[1:].replace('}else', '\t}else', 1), 1)
b = 'static void\nemmcclk(uint freq)'
if s.count(b) != 1:
    sys.exit("emmc.c: emmcclk not found")
s = s.replace(b, 'unsigned xdos_wlan_sdio_hz;\t/* XDOS 0071: SDIO clock after high-speed switch */\n\n' + b)
open(p, 'w', encoding='latin-1').write(s)
