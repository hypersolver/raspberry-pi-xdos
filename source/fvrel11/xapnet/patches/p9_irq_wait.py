# 0131 (user 03:09 "Wifi 訊息可否用interrupt call back? 不要用polling"): Circle's Plan 9
# glue made sleep() a Yield() loop that re-read the condition and wakeup() a no-op, so the
# WLAN reader task polled the SDIO card ~10,000 times/s although the EMMC card interrupt
# was enabled. Now a Rendez carries a CSynchronizationEvent: sleep()/tsleep() block the task
# and the interrupt handler's wakeup() sets the event (IRQ safe). A 20 ms safety timeout
# keeps progress for a condition nobody wakes. XDOS_P9_POLL=1 restores the old loop.
# Wi-Fi 改為中斷喚醒：sleep() 阻塞任務，中斷處理呼叫 wakeup() 喚醒，不再輪詢。
import sys
h, c = sys.argv[1], sys.argv[2]
s = open(h, encoding='latin-1').read()
a = "typedef struct Rendez\n{\n}\nRendez;"
if s.count(a) != 1:
    sys.exit("p9proc.h: Rendez not found")
s = s.replace(a, "typedef struct Rendez\n{\n\tvoid *volatile pEvent;\t/* XDOS 0131: CSynchronizationEvent, created on first sleep */\n}\nRendez;")
open(h, 'w', encoding='latin-1').write(s)

s = open(c, encoding='latin-1').read()
start = s.index("void sleep (Rendez *rendez, sleephandler_t *handler, void *param)")
end = s.index("int return0 (void *param)")
new = r'''#include <circle/sched/synchronizationevent.h>
#ifndef XDOS_P9_POLL
#define XDOS_P9_POLL	0
#endif
#ifndef XDOS_P9_SAFETY_US
#define XDOS_P9_SAFETY_US	20000
#endif

static CSynchronizationEvent *XdosRendezEvent (Rendez *rendez)
{
	if (rendez->pEvent == 0)
	{
		rendez->pEvent = new CSynchronizationEvent;
	}
	return (CSynchronizationEvent *) rendez->pEvent;
}

void sleep (Rendez *rendez, sleephandler_t *handler, void *param)
{
#if XDOS_P9_POLL
	do
	{
		CScheduler::Get ()->Yield ();
	}
	while ((*handler) (param) == 0);
#else
	CSynchronizationEvent *pEvent = XdosRendezEvent (rendez);
	while ((*handler) (param) == 0)
	{
		pEvent->Clear ();
		if ((*handler) (param) != 0)	// the interrupt may have come in between
		{
			break;
		}
		pEvent->WaitWithTimeout (XDOS_P9_SAFETY_US);
	}
#endif
}

void tsleep (Rendez *rendez, sleephandler_t *handler, void *param, unsigned msecs)
{
#if XDOS_P9_POLL
	unsigned start = m->ticks;
	do
	{
		if (m->ticks-start > msecs*HZ/1000)
		{
			break;
		}

		CScheduler::Get ()->Yield ();
	}
	while ((*handler) (param) == 0);
#else
	CSynchronizationEvent *pEvent = XdosRendezEvent (rendez);
	const unsigned nStart = CTimer::GetClockTicks ();
	const unsigned nTimeout = msecs * 1000U;
	while ((*handler) (param) == 0)
	{
		const unsigned nElapsed = CTimer::GetClockTicks () - nStart;
		if (nElapsed >= nTimeout)
		{
			break;
		}
		pEvent->Clear ();
		if ((*handler) (param) != 0)
		{
			break;
		}
		unsigned nWait = nTimeout - nElapsed;
		if (nWait > XDOS_P9_SAFETY_US && handler != return0)
		{
			nWait = XDOS_P9_SAFETY_US;
		}
		pEvent->WaitWithTimeout (nWait);
	}
#endif
}

void wakeup (Rendez *rendez)
{
#if !XDOS_P9_POLL
	CSynchronizationEvent *pEvent = (CSynchronizationEvent *) rendez->pEvent;
	if (pEvent != 0)
	{
		pEvent->Set ();		// IRQ safe
	}
#endif
}

'''
s = s[:start] + new + s[end:]
open(c, 'w', encoding='latin-1').write(s)
print("p9: interrupt wakeup", "poll" if False else "event")
