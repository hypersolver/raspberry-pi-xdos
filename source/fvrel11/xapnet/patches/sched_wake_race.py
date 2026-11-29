"""XDOS 0170: Circle scheduler race behind the 2026-11-28 freezes (IDLE_HANG_ZH.md).
Panic seen at 13:55:26: "scheduler.cpp(413): assertion failed: pTask->GetState () ==
TaskStateBlocked || pTask->GetState () == TaskStateBlockedWithTimeout".
CSynchronizationEvent::WaitWithTimeout() -> BlockTask(): when the timeout expires,
GetNextTask() marks the task Ready but leaves it in the event's wait list; the task only
removes itself after it runs again. If the event is Set() in that window (XDOS sets several
events from USB / SD interrupts: LAN7800 bulk-in, SD done, Wi-Fi), WakeTasks() finds a Ready
task in the list and asserts (debug) or logs a panic (NDEBUG): the whole Pi stops.
Fix: WakeTasks() leaves an already Ready task as it is (it was woken by its timeout and will
see GetWakeTicks() == 0); only blocked tasks are made Ready. Counter: xdos_sched_wake_ready.
No non-ASCII text below (latin-1 file)."""
import sys
p = sys.argv[1]
s = open(p, encoding="latin-1").read()
if "XDOS 0170" in s:
    print("scheduler: wake race already patched"); sys.exit(0)
old = '''	while (pTask)
	{
#ifdef NDEBUG
		if (   pTask == 0
		    ||    (pTask->GetState () != TaskStateBlocked
		       && pTask->GetState () != TaskStateBlockedWithTimeout))
		{
			CLogger::Get ()->Write (FromScheduler, LogPanic, "Tried to wake non-blocked task");
		}
#else
		assert (pTask != 0);
		assert (   pTask->GetState () == TaskStateBlocked
		        || pTask->GetState () == TaskStateBlockedWithTimeout);
#endif

		pTask->SetState (TaskStateReady);
'''
assert s.count(old) == 1, "WakeTasks body not found"
new = '''	while (pTask)
	{
		/* XDOS 0170: a task whose timeout expired is Ready but still listed here until it
		   runs and unlinks itself; an event Set() from an interrupt in that window used to
		   assert / panic and stop the Pi. Leave it Ready (its wake ticks are 0 = timeout). */
		if (   pTask->GetState () != TaskStateBlocked
		    && pTask->GetState () != TaskStateBlockedWithTimeout)
		{
			++xdos_sched_wake_ready;
			CTask* pSkip = pTask->m_pWaitListNext;
			pTask->m_pWaitListNext = 0;
			pTask = pSkip;
			continue;
		}

		pTask->SetState (TaskStateReady);
'''
s = s.replace(old, new)
anchor = "void CScheduler::WakeTasks (CTask **ppWaitListHead)"
assert s.count(anchor) == 1
s = s.replace(anchor, 'extern "C" { volatile unsigned xdos_sched_wake_ready; }\t/* XDOS 0170 */\n\n' + anchor)
open(p, "w", encoding="latin-1").write(s)
print("scheduler: WakeTasks tolerates timed-out tasks (XDOS 0170)")
