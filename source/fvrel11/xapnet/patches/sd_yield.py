# 0133 (user 04:18: test SD DMA under a real download; with nothing else to do PIO may
# be faster): let the CPU do other work while the SD card transfers.
# 1. FatFs volume lock (addon/fatfs/ffsystem.cpp): Circle used a task-level spin lock;
#    a task that yields while holding it would dead-lock another core-0 task that waits
#    for it. Now an atomic flag: a core-0 task that cannot get it yields; other cores
#    (and non-task levels) spin as before.
# 2. CMMCHost::RequestSync: while xdos_sd_yield is set (UART "SDDMA YIELD"), a core-0
#    task waits for the request with Yield() instead of spinning.
# 讓 SD 傳輸期間 CPU 可以做別的事（檔案系統鎖可讓出；RequestSync 可讓出）。
import sys
ff, mh = sys.argv[1], sys.argv[2]
s = open(ff, encoding='latin-1').read()
a = "static CGenericLock *s_pMutex[FF_VOLUMES + 1] = {0};"
if s.count(a) != 1:
    sys.exit("ffsystem.cpp: s_pMutex not found")
s = s.replace(a, r'''#include <circle/sched/scheduler.h>
#include <circle/sched/synchronizationevent.h>
#include <circle/multicore.h>
#include <circle/synchronize.h>

class CXdosFfLock	// XDOS 0133/0134: a core-0 task that cannot get it blocks until Release()
{
public:
	CXdosFfLock (void) : m_nLocked (0) {}

	void Acquire (void)
	{
		while (__atomic_exchange_n (&m_nLocked, 1, __ATOMIC_ACQUIRE))
		{
			if (   CScheduler::IsActive ()
#ifdef ARM_ALLOW_MULTI_CORE
			    && CMultiCoreSupport::ThisCore () == 0
#endif
			    && CurrentExecutionLevel () == TASK_LEVEL)
			{
				m_Event.Clear ();
				if (m_nLocked)
				{
					m_Event.WaitWithTimeout (100000);	// woken by Release(); 100 ms safety
				}
			}
		}
	}

	void Release (void)
	{
		__atomic_store_n (&m_nLocked, 0, __ATOMIC_RELEASE);
		m_Event.Set ();
	}

private:
	volatile int m_nLocked;
	CSynchronizationEvent m_Event;
};

static CXdosFfLock *s_pMutex[FF_VOLUMES + 1] = {0};''')
s = s.replace("s_pMutex[vol] = new CGenericLock ();", "s_pMutex[vol] = new CXdosFfLock ();")
if "new CXdosFfLock" not in s:
    sys.exit("ffsystem.cpp: new CGenericLock not found")
open(ff, 'w', encoding='latin-1').write(s)

s = open(mh, encoding='latin-1').read()
a = "\tdo\n\t{\n\t\tDataMemBarrier ();\n\t}\n\twhile (!pRequest->done);"
if s.count(a) != 1:
    sys.exit("mmchost.cpp: RequestSync loop not found")
s = s.replace(a, "\tif (   xdos_sd_yield && CScheduler::IsActive ()\t// XDOS 0134: sleep until the interrupt finishes it\n"
                 "#ifdef ARM_ALLOW_MULTI_CORE\n\t    && CMultiCoreSupport::ThisCore () == 0\n#endif\n"
                 "\t    && CurrentExecutionLevel () == TASK_LEVEL)\n\t{\n"
                 "\t\twhile (!pRequest->done)\n\t\t{\n"
                 "\t\t\ts_XdosSdDone.Clear ();\n"
                 "\t\t\tDataMemBarrier ();\n"
                 "\t\t\tif (pRequest->done)\n\t\t\t{\n\t\t\t\tbreak;\n\t\t\t}\n"
                 "\t\t\ts_XdosSdDone.WaitWithTimeout (100000);\t// set by mmc_request_done(); 100 ms safety\n"
                 "\t\t}\n\t\treturn;\n\t}\n"
                 "\tdo\n\t{\n\t\tDataMemBarrier ();\n\t}\n\twhile (!pRequest->done);")
s = s.replace("void CMMCHost::RequestSync (mmc_request *pRequest)",
              "#include <circle/sched/scheduler.h>\n#include <circle/multicore.h>\n#include <circle/synchronize.h>\n"
              "#include <circle/sched/synchronizationevent.h>\n"
              "extern \"C\" { volatile int xdos_sd_yield; }\t// XDOS 0133, UART SDDMA YIELD|NOYIELD\n"
              "static CSynchronizationEvent s_XdosSdDone;\t// XDOS 0134: set when a request completes\n\n"
              "void CMMCHost::RequestSync (mmc_request *pRequest)", 1)
a = "\tpRequest->done = 1;"
if s.count(a) != 1:
    sys.exit("mmchost.cpp: mmc_request_done not found")
s = s.replace(a, a + "\n\ts_XdosSdDone.Set ();\t// XDOS 0134: wake the waiting task (interrupt safe)")
open(mh, 'w', encoding='latin-1').write(s)
print("sd: event wait (no polling), switchable")
