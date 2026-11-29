# 0128 (user "先優化網速"): Circle's LAN7800 driver asked the USB host for one frame
# (1600 bytes) per bulk-in transfer. The chip can pack several frames into one transfer
# (burst cap is already enabled), so read up to 16 KB at a time and hand the frames out
# one by one. Frame layout as in Linux lan78xx: RX_CMD_A/B/C (10 bytes), frame incl. FCS,
# then pad so the next header is 4-byte aligned.
# LAN7800 一次 USB 傳輸收多個封包（最多 16 KB），減少 USB 往返次數。
import sys
p = sys.argv[1]
s = open(p, encoding='latin-1').read()
start = s.index('boolean CLAN7800Device::ReceiveFrame (void *pBuffer, unsigned *pResultLength)')
end = s.index('boolean CLAN7800Device::IsLinkUp (void)')
new = r'''#ifndef XDOS_LAN_RX_URB
#define XDOS_LAN_RX_URB	16384
#endif
static u8 *s_pXdosRx;		// heap, cache-line aligned for DMA
static unsigned s_nXdosRxLen, s_nXdosRxPos;

boolean CLAN7800Device::ReceiveFrame (void *pBuffer, unsigned *pResultLength)
{
	if (!m_bLinkUp)
	{
		return FALSE;
	}

	assert (m_pEndpointBulkIn != 0);
	assert (pBuffer != 0);

	if (s_pXdosRx == 0)
	{
		s_pXdosRx = new u8[XDOS_LAN_RX_URB];
		if (s_pXdosRx == 0)
		{
			return FALSE;
		}
	}

	if (s_nXdosRxPos + RX_HEADER_SIZE > s_nXdosRxLen)
	{
		s_nXdosRxPos = s_nXdosRxLen = 0;

		CUSBRequest URB (m_pEndpointBulkIn, s_pXdosRx, XDOS_LAN_RX_URB);
		const unsigned nT0 = CTimer::GetClockTicks ();
		const boolean bOK = GetHost ()->SubmitBlockingRequest (&URB);
		xdos_lan_rx_us += CTimer::GetClockTicks () - nT0;
		if (!bOK)
		{
			return FALSE;
		}

		unsigned nLength = URB.GetResultLength ();
		if (nLength < RX_HEADER_SIZE)
		{
			return FALSE;
		}
		s_nXdosRxLen = nLength;
		xdos_lan_urbs++;
	}

	const u8 *pHeader = s_pXdosRx + s_nXdosRxPos;
	u32 nRxStatus;					// RX command A
	memcpy (&nRxStatus, pHeader, sizeof nRxStatus);
	u32 nFrameLength = nRxStatus & RX_CMD_A_LEN_MASK;

	if (s_nXdosRxPos + RX_HEADER_SIZE + nFrameLength > s_nXdosRxLen)
	{
		s_nXdosRxPos = s_nXdosRxLen = 0;	// truncated: drop the rest, TCP resends
		return FALSE;
	}
	s_nXdosRxPos += RX_HEADER_SIZE + nFrameLength + (4 - ((nFrameLength + 2) % 4)) % 4;

	if (nRxStatus & RX_CMD_A_RED)
	{
		CLogger::Get ()->Write (FromLAN7800, LogWarning, "RX error (status 0x%X)", nRxStatus);

		return FALSE;
	}

	if (nFrameLength <= 4 || nFrameLength - 4 > FRAME_BUFFER_SIZE)
	{
		return FALSE;
	}
	nFrameLength -= 4;	// ignore FCS

	memcpy (pBuffer, pHeader + RX_HEADER_SIZE, nFrameLength);
	xdos_lan_rx_frames++;

	assert (pResultLength != 0);
	*pResultLength = nFrameLength;

	return TRUE;
}

'''
s = s[:start] + new + s[end:]
a = "\treturn GetHost ()->Transfer (m_pEndpointBulkOut, TxBuffer, nLength+TX_HEADER_SIZE) >= 0;"
if s.count(a) != 1:
    sys.exit("lan7800: SendFrame Transfer not found")
s = s.replace(a, "\tconst unsigned nT0 = CTimer::GetClockTicks ();\n\tconst boolean bOK = GetHost ()->Transfer (m_pEndpointBulkOut, TxBuffer, nLength+TX_HEADER_SIZE) >= 0;\n\txdos_lan_tx_us += CTimer::GetClockTicks () - nT0;\n\txdos_lan_tx_frames++;\n\treturn bOK;")
s = ("#include <circle/timer.h>\n"
     "extern \"C\" { extern volatile unsigned xdos_lan_urbs, xdos_lan_rx_frames, xdos_lan_rx_us, xdos_lan_tx_us, xdos_lan_tx_frames; }   // XDOS 0128, kernel.cpp\n") + s
open(p, 'w', encoding='latin-1').write(s)
print("lan7800: burst receive", 16384)

# 0128: Ethernet flow control. Circle wrote FLOW=0 / FCT_FLOW=0. The RX FIFO is only 12 KB,
# so a gigabit burst fills it in ~0.1 ms and frames were lost (~15% of TCP segments arrived
# after a gap). Like Linux lan78xx: send PAUSE when the FIFO holds 8.5 KB, resume at 1 KB
# (FCT_FLOW 0x211 for USB high speed), obey received PAUSE, and advertise symmetric +
# asymmetric pause in the PHY auto-negotiation. XDOS_LAN_FLOW=0 keeps Circle's setting.
# 開啟乙太網路流量控制（PAUSE），避免 12 KB 接收 FIFO 溢位掉包。
s = open(p, encoding='latin-1').read()
a = "\tif (   !WriteReg (FLOW, 0)\n\t    || !WriteReg (FCT_FLOW, 0))"
if s.count(a) != 1:
    sys.exit("lan7800: FLOW init not found")
s = s.replace(a, "#ifndef XDOS_LAN_FLOW\n#define XDOS_LAN_FLOW 1\n#endif\n#ifndef XDOS_LAN_PAUSE\n#define XDOS_LAN_PAUSE 0xFFFF\t// 512-bit-time quanta. 0x0400 (~0.5 ms) was tested: frames lost again, slower\n#endif\n"
                 "\tif (   !WriteReg (FLOW, XDOS_LAN_FLOW ? (0x40000000 | XDOS_LAN_PAUSE) : 0)\t// XDOS 0128: TX_FCEN (send PAUSE) | pause time\n"
                 "\t    || !WriteReg (FCT_FLOW, XDOS_LAN_FLOW ? 0x211 : 0))")
a = "\treturn PHYWrite (0x1D, usLEDModeSel);\n}"
if s.count(a) != 1:
    sys.exit("lan7800: InitPHY end not found")
s = s.replace(a, """\tif (!PHYWrite (0x1D, usLEDModeSel))
\t{
\t\treturn FALSE;
\t}

#if XDOS_LAN_FLOW
\t// XDOS 0128: advertise PAUSE + ASYM_PAUSE (reg 4 bits 10/11) and restart auto-negotiation
\tu16 usAdvertise, usControl;
\tif (   !PHYRead (0x04, &usAdvertise)
\t    || !PHYWrite (0x04, usAdvertise | 0x0C00)
\t    || !PHYRead (0x00, &usControl)
\t    || !PHYWrite (0x00, usControl | 0x1200))
\t{
\t\treturn FALSE;
\t}
#endif

\treturn TRUE;
}""")
open(p, 'w', encoding='latin-1').write(s)
print("lan7800: flow control", "on")

# 0128: wait for LAN7800 bulk transfers by yielding. Without NO_BUSY_WAIT, Circle's
# synchronous USB transfer spins on core 0 until the chip answers, so the task that writes
# the download to the SD card (and the UI) could not run while the net task waited for the
# next frame (30-40 % of the time). These transfers come only from the net task on core 0,
# which holds no FatFs lock, so an async request + Yield() is safe here.
# 等待網卡 USB 傳輸時讓出 CPU（只在網路工作，不持有檔案系統鎖）。
s = open(p, encoding='latin-1').read()
helper = r'''
#include <circle/sched/scheduler.h>
#ifndef XDOS_LAN_YIELD
#define XDOS_LAN_YIELD 1
#endif
static void XdosLanUrbDone (CUSBRequest *pURB, void *pParam, void *pContext)
{
	*(volatile boolean *) pParam = TRUE;
}
static boolean XdosLanSubmit (CUSBHostController *pHost, CUSBRequest *pURB)
{
#if XDOS_LAN_YIELD
	volatile boolean bDone = FALSE;
	pURB->SetCompletionRoutine (XdosLanUrbDone, (void *) &bDone, 0);
	if (!pHost->SubmitAsyncRequest (pURB))
	{
		return FALSE;
	}
	while (!bDone)
	{
		CScheduler::Get ()->Yield ();
	}
	return pURB->GetStatus ();
#else
	return pHost->SubmitBlockingRequest (pURB);
#endif
}

'''
a = "boolean CLAN7800Device::SendFrame (const void *pBuffer, unsigned nLength)"
if s.count(a) != 1:
    sys.exit("lan7800: SendFrame not found")
s = s.replace(a, helper + a)
a = "\tconst boolean bOK = GetHost ()->Transfer (m_pEndpointBulkOut, TxBuffer, nLength+TX_HEADER_SIZE) >= 0;"
if s.count(a) != 1:
    sys.exit("lan7800: SendFrame Transfer (timed) not found")
s = s.replace(a, "\tCUSBRequest TxURB (m_pEndpointBulkOut, TxBuffer, nLength+TX_HEADER_SIZE);\n"
                 "\tconst boolean bOK = XdosLanSubmit (GetHost (), &TxURB);")
a = "\t\tconst boolean bOK = GetHost ()->SubmitBlockingRequest (&URB);"
if s.count(a) != 1:
    sys.exit("lan7800: ReceiveFrame submit not found")
s = s.replace(a, "\t\tconst boolean bOK = XdosLanSubmit (GetHost (), &URB);")
open(p, 'w', encoding='latin-1').write(s)
print("lan7800: yield while waiting", "on")

# 0131 (user 03:09 "有線網路訊號 可否用interrupt call back? 不要用polling"): receive by USB
# completion callback. One bulk-in request is always queued; its completion routine
# (interrupt context) copies the frames into a 64-frame ring, queues the next request at
# once and sets xdos_lan_event, on which the net task blocks (xdos_lan_wait) instead of
# polling. ReceiveFrame() only takes frames from the ring. XDOS_LAN_IRQ_RX=0 keeps 0128.
# 有線網路改用 USB 中斷回呼收封包，網路工作在事件上等待，不再輪詢。
s = open(p, encoding='latin-1').read()
start = s.index('boolean CLAN7800Device::ReceiveFrame (void *pBuffer, unsigned *pResultLength)')
end = s.index('boolean CLAN7800Device::IsLinkUp (void)')
old = s[start:end]
irq = r'''#include <circle/sched/synchronizationevent.h>
#include <circle/synchronize.h>
#ifndef XDOS_LAN_IRQ_RX
#define XDOS_LAN_IRQ_RX	1
#endif
#if XDOS_LAN_IRQ_RX
#ifndef XDOS_LAN_RING
#define XDOS_LAN_RING	64		// frames buffered between the USB interrupt and the net task
#endif
struct TXdosLanSlot { u16 nLength; u8 Data[FRAME_BUFFER_SIZE]; };
static TXdosLanSlot *s_pXdosRing;
static volatile unsigned s_nXdosHead, s_nXdosTail;	// head: interrupt writes, tail: task reads
static volatile boolean s_bXdosRxActive;		// a bulk-in request is queued
static CSynchronizationEvent s_XdosLanEvent;
static CLAN7800Device *s_pXdosLan;
extern "C" { volatile unsigned xdos_lan_rx_drops; }
// 0153 (O2): with BIR off (0150) an idle link completes an empty bulk-in every
// microframe (~8000/s). Empty completions no longer wake the net task, and after
// xdos_lan_idle_n empty completions in a row the next bulk-in is started from a 10 ms
// kernel timer instead of at once (0 = always at once, default 1). UART: LANIDLE n.
extern "C" { volatile unsigned xdos_lan_idle_n = 1, xdos_lan_empty, xdos_lan_deferred; }   // default 1: Pi A/B idle 8000 -> ~230 IRQ/s, 16 MiB 8.1 MB/s either way
static unsigned s_nXdosEmptyRun;

void CLAN7800Device::XdosRxCompletion (CUSBRequest *pURB, void *pParam, void *pContext)
{
	CLAN7800Device *pThis = (CLAN7800Device *) pContext;
	boolean bRestart = pURB->GetStatus () != 0;
	const unsigned nFramesBefore = xdos_lan_rx_frames;
	if (bRestart)
	{
		const u8 *p = s_pXdosRx;
		unsigned nLeft = pURB->GetResultLength ();
		xdos_lan_urbs++;
		while (nLeft >= RX_HEADER_SIZE)
		{
			u32 nRxStatus;
			memcpy (&nRxStatus, p, sizeof nRxStatus);
			u32 nFrameLength = nRxStatus & RX_CMD_A_LEN_MASK;
			if (RX_HEADER_SIZE + nFrameLength > nLeft)
			{
				break;
			}
			if (   !(nRxStatus & RX_CMD_A_RED)
			    && nFrameLength > 4 && nFrameLength - 4 <= FRAME_BUFFER_SIZE)
			{
				const unsigned nNext = (s_nXdosHead + 1) % XDOS_LAN_RING;
				if (nNext != s_nXdosTail)
				{
					TXdosLanSlot *pSlot = &s_pXdosRing[s_nXdosHead];
					pSlot->nLength = nFrameLength - 4;		// without FCS
					memcpy (pSlot->Data, p + RX_HEADER_SIZE, nFrameLength - 4);
					DataMemBarrier ();
					s_nXdosHead = nNext;
					xdos_lan_rx_frames++;
				}
				else
				{
					xdos_lan_rx_drops++;		// ring full: TCP resends
				}
			}
			unsigned nUsed = RX_HEADER_SIZE + nFrameLength + (4 - ((nFrameLength + 2) % 4)) % 4;
			if (nUsed > nLeft)
			{
				break;
			}
			p += nUsed;
			nLeft -= nUsed;
		}
	}
	const boolean bEmpty = bRestart && pURB->GetResultLength () == 0;
	delete pURB;
	if (!bEmpty || xdos_lan_rx_frames != nFramesBefore)
	{
		s_XdosLanEvent.Set ();		// data or an error: wake the net task
	}
	if (bEmpty)
	{
		xdos_lan_empty++;
		s_nXdosEmptyRun++;
	}
	else
	{
		s_nXdosEmptyRun = 0;
	}
	if (bRestart && bEmpty && xdos_lan_idle_n && s_nXdosEmptyRun >= xdos_lan_idle_n)
	{
		s_nXdosEmptyRun = 0;
		xdos_lan_deferred++;
		CTimer::Get ()->StartKernelTimer (1, XdosRxDeferred, 0, pThis);	// 1 tick = 10 ms
		return;
	}
	if (!bRestart || !pThis->XdosRxStart ())	// on an error the net task restarts it
	{
		s_bXdosRxActive = FALSE;
	}
}

void CLAN7800Device::XdosRxDeferred (TKernelTimerHandle hTimer, void *pParam, void *pContext)
{
	CLAN7800Device *pThis = (CLAN7800Device *) pContext;
	if (s_pXdosLan != pThis || !pThis->XdosRxStart ())
	{
		s_bXdosRxActive = FALSE;			// the net task restarts it
		s_XdosLanEvent.Set ();
	}
}

boolean CLAN7800Device::XdosRxStart (void)
{
	CUSBRequest *pURB = new CUSBRequest (m_pEndpointBulkIn, s_pXdosRx, XDOS_LAN_RX_URB);
	if (pURB == 0)
	{
		return FALSE;
	}
	pURB->SetCompletionRoutine (XdosRxCompletion, 0, this);
	if (!GetHost ()->SubmitAsyncRequest (pURB))
	{
		delete pURB;
		return FALSE;
	}
	return TRUE;
}

boolean CLAN7800Device::ReceiveFrame (void *pBuffer, unsigned *pResultLength)
{
	if (!m_bLinkUp)
	{
		return FALSE;
	}
	if (s_pXdosRing == 0)
	{
		s_pXdosRx = new u8[XDOS_LAN_RX_URB];
		s_pXdosRing = new TXdosLanSlot[XDOS_LAN_RING];
		if (s_pXdosRx == 0 || s_pXdosRing == 0)
		{
			return FALSE;
		}
		s_pXdosLan = this;
	}
	if (!s_bXdosRxActive)
	{
		s_bXdosRxActive = TRUE;
		if (!XdosRxStart ())
		{
			s_bXdosRxActive = FALSE;
			return FALSE;
		}
	}
	if (s_nXdosTail == s_nXdosHead)
	{
		return FALSE;
	}
	DataMemBarrier ();
	const TXdosLanSlot *pSlot = &s_pXdosRing[s_nXdosTail];
	memcpy (pBuffer, pSlot->Data, pSlot->nLength);
	assert (pResultLength != 0);
	*pResultLength = pSlot->nLength;
	DataMemBarrier ();
	s_nXdosTail = (s_nXdosTail + 1) % XDOS_LAN_RING;
	return TRUE;
}
#endif

// Net task: block until the USB interrupt delivered frames or `nMicroSeconds` passed.
// Returns 0 when interrupt receive is not running (Wi-Fi, link down): the caller polls.
extern "C" int xdos_lan_wait (unsigned nMicroSeconds)
{
#if XDOS_LAN_IRQ_RX
	if (s_pXdosLan == 0 || !s_bXdosRxActive)
	{
		return 0;
	}
	s_XdosLanEvent.Clear ();
	if (s_nXdosTail == s_nXdosHead)
	{
		s_XdosLanEvent.WaitWithTimeout (nMicroSeconds);
	}
	return 1;
#else
	return 0;
#endif
}

#if !XDOS_LAN_IRQ_RX
'''
s = s[:start] + irq + old + "#endif\n\n" + s[end:]
open(p, 'w', encoding='latin-1').write(s)

# the two new members (header)
h = p.replace('lib/usb/lan7800.cpp', 'include/circle/usb/lan7800.h')
t = open(h, encoding='latin-1').read()
a = 'private:'
if t.count(a) < 1:
    sys.exit("lan7800.h: private: not found")
t = t.replace(a, 'public:\t// XDOS 0131 interrupt receive\n\tstatic void XdosRxCompletion (CUSBRequest *pURB, void *pParam, void *pContext);\n\tstatic void XdosRxDeferred (TKernelTimerHandle hTimer, void *pParam, void *pContext);\t// 0153\n\tboolean XdosRxStart (void);\n\n' + a, 1)
open(h, 'w', encoding='latin-1').write(t)
print("lan7800: interrupt receive", "on")

# 0131: with interrupt receive, Circle's USB_CFG0 setting (BIR cleared = empty bulk-in
# answered with a zero-length packet) completed the queued request 8000 times/s while idle.
# Setting BIR like Linux lan78xx (empty bulk-in -> NAK) brought that down, BUT (0150,
# user 2026-11-26 22:26 "滑鼠 鍵盤動一動之後不動了"): on the Pi's DWC OTG host the
# always-queued NAKing bulk-in is retried in hardware without end and starves the split
# interrupt transfers of low-speed devices behind the same hub: USB mouse and keyboard
# stop after a few seconds. Bisected on the Pi: C164 ok, C165 (BIR) freezes; current
# code with BIR off works. So BIR is OFF by default (Circle's ZLP setting) and
# XDOS_LAN_BIR=1 only for tests. See USB_INPUT_FREEZE_ZH/EN.md.
# 預設不再設 BIR：一直 NAK 的 bulk-in 會擠掉 hub 後面低速滑鼠／鍵盤的 split 傳輸。
s = open(p, encoding='latin-1').read()
a = "if (!ReadWriteReg (USB_CFG0, USB_CFG_BCE, ~USB_CFG_BIR))"
if s.count(a) != 1:
    sys.exit("lan7800: USB_CFG0 not found")
s = s.replace(a, "#ifndef XDOS_LAN_BIR\n#define XDOS_LAN_BIR 0\n#endif\n\tif (!ReadWriteReg (USB_CFG0, USB_CFG_BCE | (XDOS_LAN_BIR ? USB_CFG_BIR : 0), XDOS_LAN_BIR ? ~0U : ~USB_CFG_BIR))")
open(p, 'w', encoding='latin-1').write(s)
print("lan7800: BIR off (ZLP) by default; XDOS_LAN_BIR=1 for tests")
