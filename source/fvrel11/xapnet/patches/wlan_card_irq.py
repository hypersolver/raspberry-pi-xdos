# 0137: Wi-Fi SDIO card interrupt fix (see WIFI_SDIO_IRQ_EN.md).
# The Arasan EMMC host latches the CARD interrupt status while CMD52/CMD53 transfers run,
# even though DAT1 is high and the BCM43455 has nothing pending.  The Plan9 driver kept the
# CARD bit enabled in the status-enable register (Irptmask) all the time, so every pass of the
# receive loop re-latched it and the loop never slept (~13,000 passes/s, CPU0 ~82% busy idle).
# Like Linux SDHCI: enable CARD status latching only while waiting for the card, mask it while
# the driver talks to the card.  A real (level) card interrupt is still seen when re-enabled.
# Wi-Fi 卡中斷修正：只在等待網卡時才讓控制器鎖存 CARD 狀態，和網卡傳資料時遮蔽。
import sys
emmc = sys.argv[1]
s = open(emmc, encoding='latin-1').read()

a = "\tWR(Irpten, 0);\n\tWR(Irptmask, ~0);\n\tWR(Interrupt, ~0);\n\tintrenable(IRQmmc, mmcinterrupt, nil, 0, \"mmc\");\n"
if s.count(a) != 1:
    sys.exit("emmc.c: emmcenable not found")
s = s.replace(a, "\tWR(Irpten, 0);\n\tWR(Irptmask, ~Cardintr);\n\tWR(Interrupt, ~0);\n\tintrenable(IRQmmc, mmcinterrupt, nil, 0, \"mmc\");\n")

a = ("\tr = (u32int*)EMMCREGS;\n\tWR(Interrupt, Cardintr);\n\twhile(((i = r[Interrupt]) & Cardintr) == 0){\n"
     "\t\tif(!wait)\n\t\t\treturn 0;\n\t\tWR(Irpten, r[Irpten] | Cardintr);\n\t\tsleep(&emmc.cardr, cardintready, 0);\n\t}\n"
     "\tWR(Interrupt, Cardintr);\n\treturn i;\n")
if s.count(a) != 1:
    sys.exit("emmc.c: sdiocardintr not found")
s = s.replace(a, "\tr = (u32int*)EMMCREGS;\n\tWR(Irptmask, r[Irptmask] | Cardintr);\n\tWR(Interrupt, Cardintr);\n"
                 "\twhile(((i = r[Interrupt]) & Cardintr) == 0){\n"
                 "\t\tif(!wait){\n\t\t\tWR(Irptmask, r[Irptmask] & ~Cardintr);\n\t\t\treturn 0;\n\t\t}\n"
                 "\t\tWR(Irpten, r[Irpten] | Cardintr);\n\t\tsleep(&emmc.cardr, cardintready, 0);\n\t}\n"
                 "\tWR(Irptmask, r[Irptmask] & ~Cardintr);\n\tWR(Interrupt, Cardintr);\n\treturn i;\n")
open(emmc, 'w', encoding='latin-1').write(s)
print("wlan: card interrupt latched only while waiting (0137)")
