# 0139 diagnosis: count IRQs per line on core 0 ([IRQS] UART line) to find what wakes CPU0.
# 每個 IRQ 來源的次數（找出 CPU0 被誰叫醒）。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
a = "boolean CInterruptSystem::CallIRQHandler (unsigned nIRQ)\n{\n\tassert (nIRQ < IRQ_LINES);\n"
if s.count(a) != 1:
    sys.exit("interrupt.cpp: CallIRQHandler not found")
s = s.replace(a, 'extern "C" { volatile unsigned xdos_irq_count[IRQ_LINES], xdos_irq_local_mc, xdos_irq_last; }\n\n' + a + "\txdos_irq_count[nIRQ]++;\n\txdos_irq_last = nIRQ;\n")
# 0141 hang monitor breadcrumbs: inside IRQ / FIQ (core 0)
a = "\tCInterruptSystem::InterruptHandler ();\n\n\tif (bProf)\n"
if s.count(a) != 1:
    sys.exit("interrupt.cpp: IRQ wrapper not found")
s = s.replace(a, "\tif (bProf) xdos_in_irq = 1;\n\tCInterruptSystem::InterruptHandler ();\n\tif (bProf) xdos_in_irq = 0;\n\n\tif (bProf)\n")
a = "static void XdosFiqWrapper (void *)\n{\n\tconst unsigned t0 = read32 (ARM_SYSTIMER_CLO);\n\t(*s_XdosFiqHandler) (s_XdosFiqParam);\n"
if s.count(a) != 1:
    sys.exit("interrupt.cpp: FIQ wrapper not found")
s = s.replace(a, 'extern "C" { volatile unsigned xdos_in_irq, xdos_in_fiq; }\n' + "static void XdosFiqWrapper (void *)\n{\n\tconst unsigned t0 = read32 (ARM_SYSTIMER_CLO);\n\txdos_in_fiq = 1;\n\t(*s_XdosFiqHandler) (s_XdosFiqParam);\n\txdos_in_fiq = 0;\n")
a = "\tif (CMultiCoreSupport::LocalInterruptHandler ())\n\t{\n\t\treturn;\n\t}\n"
if s.count(a) == 1:
    s = s.replace(a, "\tif (CMultiCoreSupport::LocalInterruptHandler ())\n\t{\n\t\txdos_irq_local_mc++;\n\t\treturn;\n\t}\n")
open(p, 'w', encoding='latin-1').write(s)
print("interrupt: per-line IRQ counters (0139 diagnosis)")
