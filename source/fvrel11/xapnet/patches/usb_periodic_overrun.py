# 0139: stop the USB periodic "frame overrun" storm on the Pi 3B+ (wired LAN active).
# Measured with UART [USB]/[IRQS] lines, network idle: interrupt-endpoint IN requests of
# USB devices 1 and 2 (EP1 IN, the LAN7515 hub and LAN7800 status endpoints) completed as
# failed ~6,000-7,400 times/s with USBErrorFrameOverrun (channel status HALTED|FRMOVRUN,
# no data).  Each failure is a completion (MPHI IRQ #32, ~3,200/s) and the class driver
# re-submits at once, so the endpoint interval is ignored: ~5-7% of CPU0 for nothing.
# A frame overrun on a periodic IN that moved no data means "no data in this
# microframe", like NAK: queue the same transfer again after the endpoint interval
# (QueueDelayedTransaction, as Circle does for NAK).  SOF interrupts stay on.
# UART "USBFO 0|1" switches the fix off/on for A/B tests.
# 週期性 IN 端點沒資料的 FrameOverrun 比照 NAK，依端點間隔延後重試（SOF 不關）。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()

a = "#include <assert.h>\n"
if s.count(a) < 1:
    sys.exit("dwhcidevice.cpp: include not found")
s = s.replace(a, a + '''
extern "C" {
volatile unsigned xdos_usb_fo_fix = 1;	// UART "USBFO 0|1"
volatile unsigned xdos_usb_fo_n;
volatile unsigned xdos_usb_done[4][2], xdos_usb_lastfail, xdos_usb_lastst;	// [control, iso, bulk, interrupt][failed, ok]
}
''', 1)

a = "\t\telse if (nStatus & DWHCI_HOST_CHAN_INT_ERROR_MASK)\n\t\t{\n\t\t\tLogTransactionFailed (nStatus);\n\n\t\t\tpURB->SetStatus (0);"
if s.count(a) != 1:
    sys.exit("dwhcidevice.cpp: no-split error branch not found")
s = s.replace(a, '''#ifdef USE_USB_SOF_INTR
		else if (   xdos_usb_fo_fix
			 && (nStatus & DWHCI_HOST_CHAN_INT_FRAME_OVERRUN)
			 && !(nStatus & (DWHCI_HOST_CHAN_INT_ERROR_MASK & ~DWHCI_HOST_CHAN_INT_FRAME_OVERRUN))
			 && pStageData->IsPeriodic ()
			 && !pStageData->IsIsochronous ()
			 && pStageData->IsDirectionIn ()
			 && pStageData->GetResultLen () == 0
			 && !pStageData->IsTimeout ())
		{
			// 0139: periodic IN without data: poll again after the endpoint interval, as for NAK
			xdos_usb_fo_n++;
			m_pStageData[nChannel] = 0;
			FreeChannel (nChannel);

			QueueDelayedTransaction (pStageData);

			break;
		}
#endif
''' + a)

# Completed requests by endpoint type and result, last failure ([USB] line).
a = "void CDWHCIDevice::CompleteRequest (CUSBRequest *pURB)\n{\n\tassert (pURB != 0);\n"
if s.count(a) != 1:
    sys.exit("dwhcidevice.cpp: CompleteRequest not found")
s = s.replace(a, a + "\t{\n\t\tconst unsigned t = (unsigned) pURB->GetEndpoint ()->GetType ();\n"
                 "\t\tif (t < 4) xdos_usb_done[t][pURB->GetStatus () ? 1 : 0]++;\n"
                 "\t\tif (!pURB->GetStatus ()) { CUSBEndpoint *e = pURB->GetEndpoint ();"
                 " xdos_usb_lastfail = (e->GetDevice ()->GetAddress () << 24) | (e->GetNumber () << 16) | (e->IsDirectionIn () ? 0x8000 : 0)"
                 " | (t << 8) | (unsigned) pURB->GetUSBError (); xdos_usb_lastst = xdos_usb_site; }\n\t}\n")
import re
s = s.replace("volatile unsigned xdos_usb_done[4][2], xdos_usb_lastfail, xdos_usb_lastst;", "volatile unsigned xdos_usb_done[4][2], xdos_usb_lastfail, xdos_usb_lastst, xdos_usb_site;", 1)
lines = s.split("\n")
for i, l in enumerate(lines):
    if l.strip() == "CompleteRequest (pURB);" and "void CDWHCIDevice::CompleteRequest" not in l:
        lines[i] = l.replace("CompleteRequest (pURB);", "xdos_usb_site = %d; CompleteRequest (pURB);" % (i + 1))
s = "\n".join(lines)
open(p, 'w', encoding='latin-1').write(s)
print("usb: periodic IN frame overrun re-polled after the interval (0139)")
